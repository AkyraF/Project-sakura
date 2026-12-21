/*
 * EffectChain.cpp - class for processing and effects chain
 *
 * Copyright (c) 2006-2008 Danny McRae <khjklujn/at/users.sourceforge.net>
 * Copyright (c) 2008-2009 Tobias Doerffel <tobydox/at/users.sourceforge.net>
 *
 * This file is part of LMMS - https://lmms.io
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public
 * License as published by the Free Software Foundation; either
 * version 2 of the License, or (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * General Public License for more details.
 *
 * You should have received a copy of the GNU General Public
 * License along with this program (see COPYING); if not, write to the
 * Free Software Foundation, Inc., 51 Franklin Street, Fifth Floor,
 * Boston, MA 02110-1301 USA.
 *
 */

#include "EffectChain.h"

#include <QDomDocument>
#include <QDomElement>
#include <cassert>

#include "AudioBuffer.h"
#include "DeprecationHelper.h"
#include "Effect.h"
#include "DummyEffect.h"

namespace lmms
{

namespace
{

void saveEffectToDom( QDomDocument& doc, QDomElement& parent, Effect* effect )
{
	if( auto dummy = dynamic_cast<DummyEffect*>( effect ) )
	{
		parent.appendChild( doc.importNode( dummy->originalPluginData(), true ) );
	}
	else
	{
		QDomElement ef = effect->saveState( doc, parent );
		ef.setAttribute( "name", QString::fromUtf8( effect->descriptor()->name ) );
		ef.appendChild( effect->key().saveXML( doc ) );
	}
}


Effect* instantiateEffectFromDom( EffectChain* chain, const QDomElement& effectData )
{
	const QString name = effectData.attribute( "name" );
	EffectKey key( effectData.elementsByTagName( "key" ).item( 0 ).toElement() );

	Effect* e = Effect::instantiate( name.toUtf8(), chain, &key );
	if( e != nullptr && e->isOkay() && e->nodeName() == effectData.nodeName() )
	{
		e->restoreState( effectData );
		return e;
	}

	delete e;
	return new DummyEffect( chain->parentModel(), effectData );
}

} // namespace


EffectChain::EffectChain( Model * _parent ) :
	Model( _parent ),
	SerializingObject(),
	m_enabledModel( false, nullptr, tr( "Effects enabled" ) )
{
}




EffectChain::~EffectChain()
{
	clear();
}




void EffectChain::saveSettings( QDomDocument & _doc, QDomElement & _this )
{
	m_enabledModel.saveSettings( _doc, _this, "enabled" );
	_this.setAttribute("numofeffects", static_cast<int>(m_effects.size()));

	for( Effect* effect : m_effects)
	{
		saveEffectToDom( _doc, _this, effect );
	}
}




void EffectChain::loadSettings( const QDomElement & _this )
{
	clear();

	// TODO This method should probably also lock the audio engine

	m_enabledModel.loadSettings( _this, "enabled" );

	const int plugin_cnt = _this.attribute( "numofeffects" ).toInt();

	QDomNode node = _this.firstChild();
	int fx_loaded = 0;
	while( !node.isNull() && fx_loaded < plugin_cnt )
	{
		if( node.isElement() && node.nodeName() == "effect" )
		{
			m_effects.push_back( instantiateEffectFromDom( this, node.toElement() ) );
			++fx_loaded;
		}
		node = node.nextSibling();
	}

	emit dataChanged();
}




void EffectChain::appendEffect( Effect * _effect )
{
	Engine::audioEngine()->requestChangeInModel();
	m_effects.push_back(_effect);
	Engine::audioEngine()->doneChangeInModel();

	m_enabledModel.setValue( true );

	emit dataChanged();
}




void EffectChain::removeEffect( Effect * _effect )
{
	Engine::audioEngine()->requestChangeInModel();

	auto found = std::find(m_effects.begin(), m_effects.end(), _effect);
	if( found == m_effects.end() )
	{
		Engine::audioEngine()->doneChangeInModel();
		return;
	}
	m_effects.erase( found );

	Engine::audioEngine()->doneChangeInModel();

	if (m_effects.empty())
	{
		m_enabledModel.setValue( false );
	}

	emit dataChanged();
}




void EffectChain::moveDown( Effect * _effect )
{
	if (_effect != m_effects.back())
	{
		auto it = std::find(m_effects.begin(), m_effects.end(), _effect);
		assert(it != m_effects.end());
		std::swap(*std::next(it), *it);
	}
}




void EffectChain::moveUp( Effect * _effect )
{
	if (_effect != m_effects.front())
	{
		auto it = std::find(m_effects.begin(), m_effects.end(), _effect);
		assert(it != m_effects.end());
		std::swap(*std::prev(it), *it);
	}
}




bool EffectChain::processAudioBuffer(AudioBuffer& buffer)
{
	if( m_enabledModel.value() == false )
	{
		return false;
	}

	bool moreEffects = false;
	for (Effect* effect : m_effects)
	{
		moreEffects |= effect->processAudioBuffer(buffer);
	}

	return moreEffects;
}




void EffectChain::replaceEffects( EffectList && newEffects, bool enabled )
{
	emit aboutToClear();

	Engine::audioEngine()->requestChangeInModel();
	m_effects.swap( newEffects );
	Engine::audioEngine()->doneChangeInModel();

	for( Effect* e : newEffects )
	{
		delete e;
	}

	m_enabledModel.setValue( enabled );
	emit dataChanged();
}


QString EffectChain::saveToXml() const
{
	QDomDocument doc;
	QDomElement root = doc.createElement( "lmms-effectchain" );
	root.setAttribute( "version", 1 );
	doc.appendChild( root );

	QDomElement chain = doc.createElement( nodeName() );
	root.appendChild( chain );
	const_cast<EffectChain*>( this )->saveSettings( doc, chain );

	return doc.toString( -1 );
}


bool EffectChain::loadFromXml( const QString & xml )
{
	if( xml.isEmpty() )
	{
		return false;
	}

	QDomDocument doc;
	if( !lmms::setContent( doc, xml.toUtf8() ) )
	{
		return false;
	}

	const QDomElement root = doc.documentElement();
	if( root.tagName() != "lmms-effectchain" )
	{
		return false;
	}

	const QDomElement chainElement = root.firstChildElement( nodeName() );
	if( chainElement.isNull() )
	{
		return false;
	}

	EffectList newEffects;
	const int pluginCnt = chainElement.attribute( "numofeffects" ).toInt();
	QDomNode node = chainElement.firstChild();
	while( !node.isNull() && static_cast<int>( newEffects.size() ) < pluginCnt )
	{
		if( node.isElement() && node.nodeName() == "effect" )
		{
			newEffects.push_back( instantiateEffectFromDom( this, node.toElement() ) );
		}
		node = node.nextSibling();
	}

	BoolModel enabledModel( false, nullptr, QString() );
	enabledModel.loadSettings( chainElement, "enabled" );

	replaceEffects( std::move( newEffects ), enabledModel.value() );
	return true;
}


QString EffectChain::effectToXml( const Effect * effect )
{
	if( effect == nullptr )
	{
		return {};
	}

	QDomDocument doc;
	QDomElement root = doc.createElement( "lmms-effect" );
	root.setAttribute( "version", 1 );
	doc.appendChild( root );
	saveEffectToDom( doc, root, const_cast<Effect*>( effect ) );

	return doc.toString( -1 );
}


Effect * EffectChain::insertEffectFromXml( const QString & xml, Effect * insertAfter )
{
	if( xml.isEmpty() )
	{
		return nullptr;
	}

	QDomDocument doc;
	if( !lmms::setContent( doc, xml.toUtf8() ) )
	{
		return nullptr;
	}

	const QDomElement root = doc.documentElement();
	if( root.tagName() != "lmms-effect" )
	{
		return nullptr;
	}

	const QDomElement effectData = root.firstChildElement( "effect" );
	if( effectData.isNull() )
	{
		return nullptr;
	}

	Effect* e = instantiateEffectFromDom( this, effectData );

	Engine::audioEngine()->requestChangeInModel();
	auto pos = m_effects.end();
	if( insertAfter != nullptr )
	{
		const auto it = std::find( m_effects.begin(), m_effects.end(), insertAfter );
		if( it != m_effects.end() )
		{
			pos = std::next( it );
		}
	}
	m_effects.insert( pos, e );
	Engine::audioEngine()->doneChangeInModel();

	m_enabledModel.setValue( true );
	emit dataChanged();
	return e;
}


void EffectChain::clear()
{
	emit aboutToClear();

	Engine::audioEngine()->requestChangeInModel();

	while (m_effects.size())
	{
		auto e = m_effects[m_effects.size() - 1];
		m_effects.pop_back();
		delete e;
	}

	Engine::audioEngine()->doneChangeInModel();

	m_enabledModel.setValue( false );
}

} // namespace lmms
