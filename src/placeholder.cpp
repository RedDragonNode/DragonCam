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

#include "placeholder.hpp"
#include "qrcode.hpp"

#include <QFont>
#include <QLinearGradient>
#include <QPainter>
#include <QPainterPath>

#include <algorithm>

namespace {

const QColor Red(0xD9, 0x2E, 0x45);

void DrawScales(QPainter &p, const QRect &area)
{
	/* Dragon-scale arcs like the other Dragon plugins */
	p.save();
	p.setClipRect(area);
	QPen pen(QColor(255, 255, 255, 14), 2);
	p.setPen(pen);
	p.setBrush(Qt::NoBrush);
	const int r = 34;
	for (int row = 0; row * r * 0.9 < area.height() + r; row++) {
		const int offset = (row % 2) ? r : 0;
		for (int x = -r + offset; x < area.width() + r; x += r * 2) {
			const QRectF arc(area.left() + x - r, area.top() + row * r * 0.9 - r, r * 2, r * 2);
			p.drawArc(arc, 180 * 16, 180 * 16);
		}
	}
	p.restore();
}

} // namespace

QImage RenderQr(const QString &text, int scale)
{
	const QrCode qr = QrCode::Encode(text.toStdString());
	if (!qr.Size())
		return QImage();
	const int quiet = 4;
	const int side = (qr.Size() + quiet * 2) * scale;
	QImage img(side, side, QImage::Format_ARGB32_Premultiplied);
	img.fill(Qt::white);
	QPainter p(&img);
	p.setPen(Qt::NoPen);
	p.setBrush(Qt::black);
	for (int y = 0; y < qr.Size(); y++)
		for (int x = 0; x < qr.Size(); x++)
			if (qr.Dark(x, y))
				p.drawRect((x + quiet) * scale, (y + quiet) * scale, scale, scale);
	return img;
}

QImage RenderPlaceholder(const PlaceholderInfo &info, int width, int height)
{
	const int W = 1280, H = 720;
	width = std::clamp(width, 160, 3840);
	height = std::clamp(height, 90, 3840);
	QImage img(width, height, QImage::Format_ARGB32_Premultiplied);
	QPainter p(&img);
	p.scale(width / (double)W, height / (double)H);
	p.setRenderHint(QPainter::Antialiasing);
	p.setRenderHint(QPainter::TextAntialiasing);

	QLinearGradient bg(0, 0, W, H);
	bg.setColorAt(0, QColor(0x0F, 0x0C, 0x0D));
	bg.setColorAt(1, QColor(0x4A, 0x0F, 0x1B));
	p.fillRect(QRect(0, 0, W, H), bg);
	DrawScales(p, QRect(0, 0, W, H));
	p.fillRect(0, H - 6, W, 6, Red);

	int textLeft = 80;
	const int textRight = W - 80;
	if (!info.qrText.isEmpty()) {
		const QImage qr = RenderQr(info.qrText, 1);
		if (!qr.isNull()) {
			const int side = 400;
			const QRect box(W - 80 - side, (H - side) / 2 - 10, side, side);
			QPainterPath path;
			path.addRoundedRect(box.adjusted(-10, -10, 10, 10), 18, 18);
			p.fillPath(path, Qt::white);
			p.save();
			p.setRenderHint(QPainter::SmoothPixmapTransform, false);
			p.drawImage(box, qr);
			p.restore();
			QFont f("Segoe UI", 15);
			p.setFont(f);
			p.setPen(QColor(255, 255, 255, 170));
			p.drawText(QRect(box.left() - 40, box.bottom() + 18, box.width() + 80, 34), Qt::AlignCenter,
				   info.qrCaption);
		}
	}
	const int textWidth = (info.qrText.isEmpty() ? textRight : W - 80 - 400 - 60) - textLeft;

	QFont logo("Segoe UI", 44, QFont::Bold);
	p.setFont(logo);
	p.setPen(Qt::white);
	const int logoY = 130;
	p.drawText(textLeft, logoY, QStringLiteral("Dragon"));
	const int dragonW = p.fontMetrics().horizontalAdvance(QStringLiteral("Dragon"));
	p.setPen(Red);
	p.drawText(textLeft + dragonW, logoY, QStringLiteral("Cam"));

	QFont srcFont("Segoe UI", 20);
	p.setFont(srcFont);
	p.setPen(QColor(255, 255, 255, 190));
	p.drawText(QRect(textLeft, logoY + 18, textWidth, 40), Qt::AlignLeft | Qt::AlignVCenter,
		   p.fontMetrics().elidedText(info.source, Qt::ElideRight, textWidth));

	QFont titleFont("Segoe UI", 30, QFont::DemiBold);
	p.setFont(titleFont);
	p.setPen(Qt::white);
	QRect titleRect(textLeft, 250, textWidth, 130);
	p.drawText(titleRect, Qt::AlignLeft | Qt::AlignTop | Qt::TextWordWrap, info.title);

	QFont detailFont("Segoe UI", 18);
	p.setFont(detailFont);
	p.setPen(QColor(255, 255, 255, 200));
	p.drawText(QRect(textLeft, 390, textWidth, 120), Qt::AlignLeft | Qt::AlignTop | Qt::TextWordWrap, info.detail);

	if (!info.addresses.isEmpty() || info.port) {
		QFont addrFont("Consolas", 18);
		p.setFont(addrFont);
		p.setPen(QColor(255, 255, 255, 150));
		QStringList lines;
		lines << QStringLiteral("PC: %1").arg(info.pc);
		QStringList shown = info.addresses.mid(0, 3);
		for (const QString &a : shown)
			lines << QStringLiteral("%1:%2").arg(a).arg(info.port);
		lines << QStringLiteral("USB: 127.0.0.1:%1").arg(info.port);
		p.drawText(QRect(textLeft, 520, textWidth, 170), Qt::AlignLeft | Qt::AlignTop, lines.join('\n'));
	}
	p.end();
	return img;
}
