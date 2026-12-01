/*
 * InternetAccessControlFeaturePlugin.cpp - implementation of InternetAccessControlFeaturePlugin
 *
 * Part of Veyon Community Addons
 */

#include <QCoreApplication>
#include <QMainWindow>
#include <QToolButton>

#include "InternetAccessControlFeaturePlugin.h"
#include "InternetAccessControlConfigurationPage.h"
#include "WindowsFirewallController.h"
#include "ComputerControlInterface.h"
#include "FeatureWorkerManager.h"
#include "Logger.h"
#include "VeyonMasterInterface.h"
#include "VeyonServerInterface.h"
#include "VeyonWorkerInterface.h"

InternetAccessControlFeaturePlugin::InternetAccessControlFeaturePlugin( QObject* parent ) :
	QObject( parent ),
	m_configuration( &VeyonCore::config() ),
	m_internetAccessControlFeature(
		QStringLiteral( "InternetAccessControl" ),
		Feature::Flag::Action | Feature::Flag::AllComponents,
		Feature::Uid( "b7218ac0-4592-4e4b-a256-d71fa9e31002" ),
		Feature::Uid(),
		tr( "Block Internet" ),
		tr( "Unblock Internet" ),
		tr( "Block or allow internet access on selected computers while keeping local network access active." ),
		QStringLiteral( ":/internetaccesscontrol/resources/internet-web.png" ) ),
	m_features( { m_internetAccessControlFeature } )
{
	if ( VeyonCore::component() == VeyonCore::Component::Server )
	{
		connect( VeyonCore::instance(), &VeyonCore::initialized, this, [this]() {
			if ( m_configuration.autoUnblockOnExit() && WindowsFirewallController::instance().isInternetBlocked() )
			{
				vDebug() << "Server initialized: clearing existing internet block";
				WindowsFirewallController::instance().unblockInternet();
			}
		} );
	}
}

InternetAccessControlFeaturePlugin::~InternetAccessControlFeaturePlugin()
{
	if ( VeyonCore::component() == VeyonCore::Component::Server &&
		 m_configuration.autoUnblockOnExit() &&
		 WindowsFirewallController::instance().isInternetBlocked() )
	{
		WindowsFirewallController::instance().unblockInternet();
	}
}

bool InternetAccessControlFeaturePlugin::controlFeature( Feature::Uid featureUid, Operation operation,
														 const QVariantMap& arguments,
														 const ComputerControlInterfaceList& computerControlInterfaces )
{
	Q_UNUSED( arguments )

	if ( hasFeature( featureUid ) == false )
	{
		return false;
	}

	if ( operation == Operation::Start )
	{
		vDebug() << "Starting Internet Access block on" << computerControlInterfaces.size() << "computer(s)";

		FeatureMessage message{ featureUid, FeatureCommand::BlockInternet };
		message.addArgument( Argument::BlockMode, m_configuration.blockMode() );
		message.addArgument( Argument::BlockedPorts, m_configuration.blockedPorts() );
		message.addArgument( Argument::AllowedSubnets, m_configuration.allowedSubnets() );
		message.addArgument( Argument::AllowedHosts, m_configuration.allowedHosts() );
		message.addArgument( Argument::BlockDns, m_configuration.blockDnsTraffic() );

		for ( const auto& controlInterface : computerControlInterfaces )
		{
			if ( controlInterface )
			{
				controlInterface->sendFeatureMessage( message );

				auto features = controlInterface->activeFeatures();
				if ( !features.contains( m_internetAccessControlFeature.uid() ) )
				{
					features.append( m_internetAccessControlFeature.uid() );
					controlInterface->setActiveFeatures( features );
				}
			}
		}

		m_isBlocking = true;
		updateToolbarButton( true );
		return true;
	}

	if ( operation == Operation::Stop )
	{
		vDebug() << "Stopping Internet Access block on" << computerControlInterfaces.size() << "computer(s)";

		const FeatureMessage message{ featureUid, FeatureCommand::UnblockInternet };
		for ( const auto& controlInterface : computerControlInterfaces )
		{
			if ( controlInterface )
			{
				controlInterface->sendFeatureMessage( message );

				auto features = controlInterface->activeFeatures();
				if ( features.removeAll( m_internetAccessControlFeature.uid() ) > 0 )
				{
					controlInterface->setActiveFeatures( features );
				}
			}
		}

		bool anyStillBlocked = false;
		if ( m_master )
		{
			for ( const auto& iface : m_master->allComputerControlInterfaces() )
			{
				if ( iface && iface->activeFeatures().contains( m_internetAccessControlFeature.uid() ) )
				{
					anyStillBlocked = true;
					break;
				}
			}
		}
		m_isBlocking = anyStillBlocked;
		updateToolbarButton( anyStillBlocked );
		return true;
	}

	return false;
}

bool InternetAccessControlFeaturePlugin::startFeature( VeyonMasterInterface& master, const Feature& feature,
													  const ComputerControlInterfaceList& computerControlInterfaces )
{
	if ( feature.uid() != m_internetAccessControlFeature.uid() )
	{
		return false;
	}

	m_master = &master;

	ComputerControlInterfaceList targets = computerControlInterfaces;
	if ( targets.isEmpty() )
	{
		targets = master.filteredComputerControlInterfaces();
	}
	if ( targets.isEmpty() )
	{
		targets = master.allComputerControlInterfaces();
	}

	auto* button = master.mainWindow()
		? master.mainWindow()->findChild<QToolButton*>( QStringLiteral( "InternetAccessControl" ) )
		: nullptr;
	if ( m_isBlocking && button && button->isCheckable() && !button->isChecked() )
	{
		return controlFeature( feature.uid(), Operation::Stop, {}, targets );
	}

	bool allTargetsBlocked = !targets.isEmpty();
	for ( const auto& target : targets )
	{
		if ( target && !target->activeFeatures().contains( m_internetAccessControlFeature.uid() ) )
		{
			allTargetsBlocked = false;
			break;
		}
	}

	if ( allTargetsBlocked )
	{
		return controlFeature( feature.uid(), Operation::Stop, {}, targets );
	}

	return controlFeature( feature.uid(), Operation::Start, {}, targets );
}

bool InternetAccessControlFeaturePlugin::stopFeature( VeyonMasterInterface& master, const Feature& feature,
													 const ComputerControlInterfaceList& computerControlInterfaces )
{
	if ( feature.uid() != m_internetAccessControlFeature.uid() )
	{
		return false;
	}

	// Because InternetAccessControl is an independent Action (not an exclusive Mode),
	// ignore VeyonMaster::stopAllFeatures() calls triggered when switching Modes
	// (e.g. Monitoring, Demo, Screen Lock) while the main window is still open.
	if ( !QCoreApplication::closingDown() && master.mainWindow() && master.mainWindow()->isVisible() )
	{
		return true;
	}

	if ( m_configuration.autoUnblockOnExit() )
	{
		return controlFeature( feature.uid(), Operation::Stop, {}, computerControlInterfaces );
	}

	return true;
}

void InternetAccessControlFeaturePlugin::updateToolbarButton( bool blocked )
{
	if ( !m_master || !m_master->mainWindow() )
	{
		return;
	}

	auto button = m_master->mainWindow()->findChild<QToolButton*>( QStringLiteral( "InternetAccessControl" ) );
	if ( button )
	{
		button->setCheckable( true );
		button->setChecked( blocked );
		button->setText( blocked ? tr( "Unblock Internet" ) : tr( "Block Internet" ) );
	}
}

bool InternetAccessControlFeaturePlugin::handleFeatureMessage( VeyonServerInterface& server,
															   const MessageContext& messageContext,
															   const FeatureMessage& message )
{
	Q_UNUSED( server )
	Q_UNUSED( messageContext )

	if ( message.featureUid() == m_internetAccessControlFeature.uid() )
	{
		if ( message.command<FeatureCommand>() == FeatureCommand::UnblockInternet )
		{
			vDebug() << "Server received UnblockInternet command";
			try
			{
				WindowsFirewallController::instance().unblockInternet();
			}
			catch ( ... )
			{
				vCritical() << "Exception during unblockInternet";
			}
			return true;
		}

		if ( message.command<FeatureCommand>() == FeatureCommand::BlockInternet )
		{
			vDebug() << "Server received BlockInternet command, applying firewall rules directly";

			WindowsFirewallController::Config config;

			try
			{
				if ( message.hasArgument( Argument::BlockMode ) )
				{
					config.mode = static_cast<WindowsFirewallController::BlockMode>(
						message.argument( Argument::BlockMode ).toInt() );
				}
				else
				{
					config.mode = static_cast<WindowsFirewallController::BlockMode>( m_configuration.blockMode() );
				}

				if ( message.hasArgument( Argument::BlockedPorts ) )
				{
					config.blockedPorts = message.argument( Argument::BlockedPorts ).toString();
				}
				else
				{
					config.blockedPorts = m_configuration.blockedPorts();
				}

				if ( config.blockedPorts.isEmpty() )
				{
					config.blockedPorts = QStringLiteral( "80,443,8080,8443" );
				}

				if ( message.hasArgument( Argument::AllowedSubnets ) )
				{
					config.allowedSubnets = message.argument( Argument::AllowedSubnets ).toString();
				}
				else
				{
					config.allowedSubnets = m_configuration.allowedSubnets();
				}

				if ( message.hasArgument( Argument::AllowedHosts ) )
				{
					config.allowedHosts = message.argument( Argument::AllowedHosts ).toString();
				}
				else
				{
					config.allowedHosts = m_configuration.allowedHosts();
				}

				if ( message.hasArgument( Argument::BlockDns ) )
				{
					config.blockDns = message.argument( Argument::BlockDns ).toBool();
				}
				else
				{
					config.blockDns = m_configuration.blockDnsTraffic();
				}
			}
			catch ( ... )
			{
				vWarning() << "Exception reading block parameters, using default web ports block";
			}

			try
			{
				WindowsFirewallController::instance().blockInternet( config );
			}
			catch ( ... )
			{
				vCritical() << "Exception executing blockInternet";
			}
			return true;
		}
	}

	return false;
}

bool InternetAccessControlFeaturePlugin::handleFeatureMessage( VeyonWorkerInterface& worker,
															   const FeatureMessage& message )
{
	Q_UNUSED( worker )
	Q_UNUSED( message )

	return false;
}

bool InternetAccessControlFeaturePlugin::isFeatureActive( VeyonServerInterface& server, Feature::Uid featureUid ) const
{
	Q_UNUSED( server )

	if ( featureUid == m_internetAccessControlFeature.uid() )
	{
		try
		{
			return WindowsFirewallController::instance().isInternetBlocked();
		}
		catch ( ... )
		{
			return false;
		}
	}

	return false;
}

ConfigurationPage* InternetAccessControlFeaturePlugin::createConfigurationPage()
{
	return new InternetAccessControlConfigurationPage( m_configuration );
}

IMPLEMENT_CONFIG_PROXY(InternetAccessControlConfiguration)
