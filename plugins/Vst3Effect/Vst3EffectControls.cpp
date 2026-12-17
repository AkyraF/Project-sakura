/*
 * Vst3EffectControls.cpp - controls for VST3 effect plug-ins
 *
 * Copyright (c) 2026 LMMS VST3 fork contributors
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

#include "Vst3EffectControls.h"

#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QVBoxLayout>

#include "EffectControlDialog.h"
#include "Vst3Effect.h"
#include "Vst3ParamDialog.h"

namespace lmms
{

Vst3EffectControls::Vst3EffectControls(Vst3Effect* effect) :
	EffectControls(effect),
	m_effect(effect)
{
}



void Vst3EffectControls::saveSettings( QDomDocument & _doc, QDomElement & _this )
{
	_this.setAttribute( "plugin", m_effect->m_key.attributes.value("file") );
	QMutexLocker locker( &m_effect->m_pluginMutex );
	if( m_effect->m_plugin != nullptr )
	{
		_this.setAttribute( "guivisible", m_effect->m_plugin->editorVisible() ? 1 : 0 );
		const QByteArray state = m_effect->m_plugin->saveState();
		if( !state.isEmpty() )
			_this.setAttribute( "state", QString::fromLatin1( state.toBase64() ) );
		m_effect->m_parameters.saveSettings( _doc, _this );
	}
}



void Vst3EffectControls::loadSettings( const QDomElement & _this )
{
	QMutexLocker locker( &m_effect->m_pluginMutex );
	if( m_effect->m_plugin != nullptr )
	{
		m_guiVisible = _this.attribute( "guivisible" ).toInt();

		const QString state = _this.attribute( "state" );
		if( !state.isEmpty() )
			m_effect->m_plugin->loadState( QByteArray::fromBase64( state.toLatin1() ) );

		m_effect->m_parameters.loadSettings( _this );
		m_effect->m_parameters.syncNonAutomatedFromPlugin();

		if( m_guiVisible )
			m_effect->m_plugin->showEditor();
		else
			m_effect->m_plugin->hideEditor();
	}
}



int Vst3EffectControls::controlCount()
{
	return m_effect->m_plugin != nullptr ? 1 : 0;
}



gui::EffectControlDialog* Vst3EffectControls::createView()
{
	auto* dialog = new gui::Vst3EffectControlDialog( this );
	return dialog;
}



void Vst3EffectControls::togglePluginUi()
{
	QMutexLocker locker( &m_effect->m_pluginMutex );
	if( m_effect->m_plugin != nullptr )
	{
		m_effect->m_plugin->toggleEditor();
		m_guiVisible = m_effect->m_plugin->editorVisible();
	}
}



namespace gui
{

Vst3EffectControlDialog::Vst3EffectControlDialog( Vst3EffectControls * _controls ) :
	EffectControlDialog( _controls ),
	m_controls( _controls )
{
	auto* layout = new QVBoxLayout( this );

	auto* nameLabel = new QLabel( this );
	if( _controls->vst3Effect() )
	{
		auto* effect = _controls->vst3Effect();
		if( effect->plugin() )
		{
			auto* p = effect->plugin();
			nameLabel->setText( p->name().isEmpty()
				? tr( "VST3 plug-in" )
				: p->name() + ( p->vendor().isEmpty()
					? QString()
					: QStringLiteral(" by ") + p->vendor() ) );
		}
		else
			nameLabel->setText( tr( "No VST3 plug-in loaded" ) );
	}
	layout->addWidget( nameLabel );

	auto* buttons = new QHBoxLayout;
	m_toggleButton = new QPushButton( tr( "Plug-in GUI" ), this );
	m_toggleButton->setCheckable( true );
	connect( m_toggleButton, &QPushButton::clicked, this,
			&Vst3EffectControlDialog::togglePluginUi );

	auto* paramsButton = new QPushButton( tr( "Parameters..." ), this );
	connect( paramsButton, &QPushButton::clicked, this,
			&Vst3EffectControlDialog::manageParameters );

	auto* closeButton = new QPushButton( tr( "Close" ), this );
	connect( closeButton, &QPushButton::clicked, this, &QWidget::close );

	buttons->addWidget( m_toggleButton );
	buttons->addWidget( paramsButton );
	buttons->addStretch();
	buttons->addWidget( closeButton );
	layout->addLayout( buttons );

	if( _controls->vst3Effect() )
	{
		auto* effect = _controls->vst3Effect();
		if( effect->plugin() )
		{
			m_toggleButton->setChecked( effect->plugin()->editorVisible() );
			m_toggleButton->setEnabled( effect->plugin()->hasEditor() );
		}
		else
			m_toggleButton->setEnabled( false );
	}
}



void Vst3EffectControlDialog::togglePluginUi()
{
	m_controls->togglePluginUi();
	auto* effect = m_controls->vst3Effect();
	if( effect && effect->plugin() )
		m_toggleButton->setChecked( effect->plugin()->editorVisible() );
}



void Vst3EffectControlDialog::manageParameters()
{
	auto* effect = m_controls->vst3Effect();
	if( !effect || !effect->plugin() )
		return;
	if( effect->paramDialog() )
	{
		effect->paramDialog()->raise();
		effect->paramDialog()->activateWindow();
		return;
	}
	auto* dialog = new Vst3ParamDialog( effect->plugin(), &effect->m_parameters, nullptr );
	effect->paramDialog() = dialog;
	dialog->show();
}



} // namespace gui
} // namespace lmms
