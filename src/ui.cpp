/*
DragonCam - use your phone as a camera in OBS Studio
Copyright (C) 2026 RedDragonNode

This program is free software; you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation; either version 2 of the License, or
(at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License along
with this program. If not, see <https://www.gnu.org/licenses/>
*/

#include "ui.hpp"
#include "placeholder.hpp"
#include "service.hpp"

#include <obs-module.h>
#include <obs-frontend-api.h>
#include <plugin-support.h>

#include <QCheckBox>
#include <QDesktopServices>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFileDialog>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPixmap>
#include <QPointer>
#include <QPushButton>
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>

using namespace dragoncam;

#define T(key) QString::fromUtf8(obs_module_text(key))

namespace {

const char *AppUrl = "https://github.com/RedDragonNode/DragonCam/releases/latest";

QPointer<QDialog> settingsDialog;
QPointer<QDialog> qrDialog;

QWidget *MainWindow()
{
	return static_cast<QWidget *>(obs_frontend_get_main_window());
}

QLabel *Footer()
{
	auto *footer = new QLabel(T("Footer.Copyright").arg(QString::fromUtf8(PLUGIN_VERSION)));
	footer->setEnabled(false);
	footer->setAlignment(Qt::AlignCenter);
	return footer;
}

class SettingsDialog : public QDialog {
public:
	explicit SettingsDialog(QWidget *parent) : QDialog(parent)
	{
		setWindowTitle(QStringLiteral("DragonCam"));
		setAttribute(Qt::WA_DeleteOnClose);
		setMinimumWidth(560);
		auto *layout = new QVBoxLayout(this);

		auto *intro = new QLabel(T("Settings.Intro"));
		intro->setWordWrap(true);
		layout->addWidget(intro);

		auto *appBox = new QGroupBox(T("Settings.App"));
		auto *appLayout = new QVBoxLayout(appBox);
		auto *appText = new QLabel(T("Settings.AppText"));
		appText->setWordWrap(true);
		appLayout->addWidget(appText);
		auto *appButton = new QPushButton(T("Settings.AppDownload"));
		connect(appButton, &QPushButton::clicked, [] { QDesktopServices::openUrl(QUrl(AppUrl)); });
		appLayout->addWidget(appButton, 0, Qt::AlignLeft);
		layout->addWidget(appBox);

		const GlobalSettings gs = Settings();

		auto *usbBox = new QGroupBox(T("Settings.Usb"));
		auto *usbLayout = new QFormLayout(usbBox);
		usb = new QCheckBox(T("Settings.UsbEnable"));
		usb->setChecked(gs.usb);
		usbLayout->addRow(usb);
		auto *pathRow = new QHBoxLayout;
		adbPath = new QLineEdit(QString::fromStdString(gs.adbPath));
		adbPath->setPlaceholderText(T("Settings.AdbAuto"));
		auto *browse = new QPushButton(T("Settings.Browse"));
		connect(browse, &QPushButton::clicked, this, [this] {
			const QString f = QFileDialog::getOpenFileName(this, T("Settings.AdbPath"), adbPath->text(),
								       QStringLiteral("adb.exe (adb.exe)"));
			if (!f.isEmpty())
				adbPath->setText(f);
		});
		pathRow->addWidget(adbPath, 1);
		pathRow->addWidget(browse);
		usbLayout->addRow(T("Settings.AdbPath"), pathRow);
		usbState = new QLabel;
		usbState->setWordWrap(true);
		usbState->setTextInteractionFlags(Qt::TextSelectableByMouse);
		usbLayout->addRow(T("Settings.UsbState"), usbState);
		auto *usbHelp = new QLabel(T("Settings.UsbHelp"));
		usbHelp->setWordWrap(true);
		usbHelp->setOpenExternalLinks(true);
		usbLayout->addRow(usbHelp);
		layout->addWidget(usbBox);

		auto *netBox = new QGroupBox(T("Settings.Network"));
		auto *netLayout = new QFormLayout(netBox);
		discovery = new QCheckBox(T("Settings.Discovery"));
		discovery->setChecked(gs.discovery);
		netLayout->addRow(discovery);
		QStringList addrs;
		for (const std::string &a : LocalAddresses())
			addrs << QString::fromStdString(a);
		auto *addrLabel =
			new QLabel(QString::fromStdString(PcName()) + QStringLiteral(" · ") +
				   (addrs.isEmpty() ? QStringLiteral("-") : addrs.join(QStringLiteral(", "))));
		addrLabel->setWordWrap(true);
		addrLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
		netLayout->addRow(T("Settings.ThisPc"), addrLabel);
		auto *fw = new QLabel(T("Settings.Firewall"));
		fw->setWordWrap(true);
		netLayout->addRow(fw);
		layout->addWidget(netBox);

		auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
		connect(buttons, &QDialogButtonBox::accepted, this, [this] {
			GlobalSettings s = Settings();
			s.usb = usb->isChecked();
			s.adbPath = adbPath->text().trimmed().toStdString();
			s.discovery = discovery->isChecked();
			SetSettings(s);
			accept();
		});
		connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
		layout->addWidget(buttons);
		layout->addWidget(Footer());

		auto *timer = new QTimer(this);
		connect(timer, &QTimer::timeout, this, [this] { RefreshUsb(); });
		timer->start(1000);
		RefreshUsb();
	}

private:
	void RefreshUsb()
	{
		const UsbState s = Usb();
		QString text;
		if (!usb->isChecked())
			text = T("Settings.UsbOff");
		else if (Sources().empty())
			text = T("Settings.UsbNoSource");
		else if (s.adb.empty())
			text = T("Settings.AdbMissing");
		else {
			text = QString::fromStdString(s.adb);
			if (s.devices.empty())
				text += QStringLiteral("\n") + T("Settings.NoDevices");
			for (const std::string &d : s.devices)
				text += QStringLiteral("\n• ") + QString::fromStdString(d);
		}
		usbState->setText(text);
	}

	QCheckBox *usb, *discovery;
	QLineEdit *adbPath;
	QLabel *usbState;
};

} // namespace

void ShowQrDialog(const std::string &source, const std::string &uri, int port)
{
	if (qrDialog)
		qrDialog->close();
	auto *dlg = new QDialog(MainWindow());
	qrDialog = dlg;
	dlg->setAttribute(Qt::WA_DeleteOnClose);
	dlg->setWindowTitle(QStringLiteral("DragonCam · ") + QString::fromStdString(source));
	auto *layout = new QVBoxLayout(dlg);

	auto *steps = new QLabel(T("Qr.Steps").arg(QString::fromStdString(PcName()), QString::fromStdString(source)));
	steps->setWordWrap(true);
	layout->addWidget(steps);

	const QImage qr = RenderQr(QString::fromStdString(uri), 8);
	auto *img = new QLabel;
	img->setPixmap(QPixmap::fromImage(qr));
	img->setAlignment(Qt::AlignCenter);
	layout->addWidget(img);

	QStringList lines;
	for (const std::string &a : LocalAddresses())
		lines << QStringLiteral("%1:%2").arg(QString::fromStdString(a)).arg(port);
	lines << QStringLiteral("USB: 127.0.0.1:%1").arg(port);
	auto *addr = new QLabel(T("Qr.Manual") + QStringLiteral("\n") + lines.join('\n'));
	addr->setTextInteractionFlags(Qt::TextSelectableByMouse);
	layout->addWidget(addr);

	auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close);
	QObject::connect(buttons, &QDialogButtonBox::rejected, dlg, &QDialog::close);
	layout->addWidget(buttons);
	layout->addWidget(Footer());
	dlg->show();
}

void OpenSettingsDialog()
{
	if (!settingsDialog)
		settingsDialog = new SettingsDialog(MainWindow());
	settingsDialog->show();
	settingsDialog->raise();
	settingsDialog->activateWindow();
}

void CloseDialogs()
{
	if (settingsDialog)
		delete settingsDialog;
	if (qrDialog)
		delete qrDialog;
}
