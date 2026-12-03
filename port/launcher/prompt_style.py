# SPDX-License-Identifier: GPL-2.0-or-later
"""Shared, deterministic painted input style. See PROMPT_STYLE.md before adding bindings.

No game artwork is shipped here: callers retain the player's original splatter frames.
All labels are supplied at render time, including newly remapped keys.
"""
import random
import sys
from pathlib import Path

from PySide6.QtCore import Qt, QRectF, QPointF
from PySide6.QtGui import QColor, QFont, QFontDatabase, QPainterPath, QPen, QPolygonF

STYLE_VERSION = 10
FIRST_LIGHT_THEME = 'first_light_neon_v1'
PAPER = QColor('#f4f3ed')
BLACK = QColor('#090b0d')
RED = QColor('#ff303b')
BLUE = QColor('#18b6f4')
YELLOW = QColor('#ffd01c')
GREY = QColor('#969b9e')
ARROWS = {'↑': (0, -1), '↓': (0, 1), '←': (-1, 0), '→': (1, 0)}
MOUSE_NAMES = {'MOUSE LEFT': 'LMB', 'MOUSE RIGHT': 'RMB', 'MOUSE MIDDLE': 'MMB',
               'MOUSE X1': 'M4', 'MOUSE X2': 'M5'}


def ensure_font():
    if 'Barlow' in QFontDatabase.families():
        return
    root = Path(getattr(sys, '_MEIPASS', Path(__file__).parent))
    for name in ('Barlow-Bold.ttf', 'Barlow-SemiBold.ttf'):
        file = root / 'qt/fonts' / name
        if file.is_file():
            QFontDatabase.addApplicationFont(str(file))


def text(painter, box, label, ink=BLACK, ratio=.76):
    """Fit the complete binding, never substitute a hard-coded default or truncate it."""
    ensure_font()
    label = MOUSE_NAMES.get(str(label).upper(), str(label))
    font = QFont('Barlow'); font.setWeight(QFont.Bold)
    size = max(6, round(box.height() * ratio))
    while size > 6:
        font.setPixelSize(size); painter.setFont(font)
        if painter.fontMetrics().horizontalAdvance(label) <= box.width() * .88:
            break
        size -= 1
    painter.setPen(ink)
    painter.drawText(box, Qt.AlignCenter, label)


def keycap(painter, box, label, ink=None, distressed=True):
    """One key silhouette for every existing or future keyboard/Xbox binding."""
    painter.save()
    color = QColor(ink) if ink is not None else QColor(PAPER)
    radius = min(box.width(), box.height()) * .14
    painter.setPen(Qt.NoPen); painter.setBrush(QColor(0, 0, 0, 210))
    painter.drawRoundedRect(box.translated(0, box.height() * .035), radius, radius)
    painter.setPen(QPen(color.darker(135), max(.6, box.height() * .016)))
    painter.setBrush(color); painter.drawRoundedRect(box, radius, radius)
    # Fine edge wear, confined to the cap. The centre stays clear for legibility.
    if distressed:
        painter.save()
        clip = QPainterPath(); clip.addRoundedRect(box, radius, radius)
        painter.setClipPath(clip)
        rng = random.Random(8017)
        painter.setPen(Qt.NoPen); painter.setBrush(QColor(0, 0, 0, 45))
        for _ in range(22):
            x = box.left() + rng.random() * box.width()
            y = box.top() + rng.choice((.025, .95)) * box.height()
            r = max(.25, box.height() * rng.uniform(.008, .022))
            painter.drawEllipse(QPointF(x, y), r * 1.5, r)
        painter.restore()
    if label in ARROWS:
        arrow(painter, box.adjusted(box.width()*.17, box.height()*.17,
                                   -box.width()*.17, -box.height()*.17), label, BLACK, False)
    else:
        text(painter, box, label)
    painter.restore()


def arrow(painter, box, label, ink=PAPER, outline=True):
    painter.save()
    dx, dy = ARROWS[label]; cx, cy = box.center().x(), box.center().y()
    r = min(box.width(), box.height()) * .42
    points = QPolygonF([QPointF(cx+dx*r, cy+dy*r),
                        QPointF(cx-dx*r-dy*r, cy-dy*r+dx*r),
                        QPointF(cx-dx*r+dy*r, cy-dy*r-dx*r)])
    painter.setPen(QPen(ink, max(1, min(box.width(), box.height())*.12),
                        Qt.SolidLine, Qt.RoundCap, Qt.RoundJoin) if outline else Qt.NoPen)
    painter.setBrush(BLACK if outline else ink); painter.drawPolygon(points)
    painter.restore()


def vivid(color):
    """Retain the source's karma/selection meaning, with readable saturated ink."""
    if color.saturationF() < .28:
        return QColor(GREY)
    hue = color.hueF()
    if hue < .08 or hue > .92:
        return QColor(RED)
    if .08 <= hue < .20:
        return QColor(YELLOW)
    if .45 < hue < .76:
        return QColor(BLUE)
    return QColor.fromHsvF(hue, max(.75, color.saturationF()), .95)


def mouse(painter, box, label, paint):
    """Outlined mouse plus an unambiguous LMB/RMB/MMB caption, on any paint colour."""
    painter.save()
    painter.setPen(QPen(PAPER, max(2, box.width()*.065), Qt.SolidLine, Qt.RoundCap, Qt.RoundJoin))
    painter.setBrush(paint)
    radius = box.width() * .45
    painter.drawRoundedRect(box, radius, radius)
    clip = QPainterPath(); clip.addRoundedRect(box, radius, radius)
    painter.save(); painter.setClipPath(clip)
    painter.setPen(Qt.NoPen); painter.setBrush(PAPER)
    if label in ('MOUSE LEFT', 'MOUSE RIGHT'):
        x = box.left() if label == 'MOUSE LEFT' else box.center().x()
        painter.drawRect(QRectF(x, box.top(), box.width()/2, box.height()*.42))
    else:
        painter.drawRoundedRect(QRectF(box.center().x()-box.width()*.07, box.top()+box.height()*.12,
                                      box.width()*.14, box.height()*.23), 2, 2)
    painter.restore()
    painter.setPen(QPen(PAPER, max(1, box.width()*.035)))
    painter.drawLine(QPointF(box.center().x(), box.top()),
                     QPointF(box.center().x(), box.top()+box.height()*.43))
    painter.drawLine(QPointF(box.left(), box.top()+box.height()*.43),
                     QPointF(box.right(), box.top()+box.height()*.43))
    painter.restore()


def gesture(painter, box, label, kind, style='keyboard'):
    """Stay inside the verified top-left overlay; leave the animated pad untouched."""
    if kind != 'swipe':
        keycap(painter, box, label)
        return
    painter.save()
    keycap(painter, QRectF(box.left(), box.top()+box.height()*.22,
                          box.width()*.46, box.height()*.56), label)
    text(painter, QRectF(box.left()+box.width()*.46, box.top()+box.height()*.2,
                         box.width()*.15, box.height()*.6), '+', PAPER)
    cx = box.left()+box.width()*.8; cy = box.center().y()
    unit = box.height()*.24
    if style == 'xbox':
        painter.setPen(QPen(PAPER, 3)); painter.setBrush(BLACK)
        painter.drawEllipse(QPointF(cx, cy), unit*.78, unit*.78)
        text(painter, QRectF(cx-unit*.7, cy-unit*.7, unit*1.4, unit*1.4), 'R', PAPER)
    for label, (dx, dy) in ARROWS.items():
        r = unit * (1.34 if style == 'xbox' else .98)
        cap = QRectF(cx+dx*r-unit*.42, cy+dy*r-unit*.42, unit*.84, unit*.84)
        if style == 'xbox':
            arrow(painter, cap, label, PAPER, False)
        else:
            keycap(painter, cap, label, distressed=False)
    painter.restore()


def neon_ink(color):
    """Keep First Light's own green/magenta/yellow identity; neutral arms glow cool white."""
    if color.saturationF() < .28:
        return QColor('#d3e8f5')
    return QColor.fromHsvF(color.hueF(), max(.78, color.saturationF()), 1.0)


def neon_keycap(painter, box, label, ink=None):
    """First Light: translucent dark centre, luminous edge and white-hot lettering."""
    painter.save()
    color = QColor(ink) if ink is not None else QColor('#70e9ff')
    radius = min(box.width(), box.height()) * .15
    painter.setPen(Qt.NoPen); painter.setBrush(QColor(3, 7, 15, 220))
    painter.drawRoundedRect(box, radius, radius)
    painter.setBrush(Qt.NoBrush)
    scale = min(box.width(), box.height())
    for fraction, alpha in ((.23, 9), (.16, 18), (.10, 40), (.05, 100), (.025, 245)):
        edge = QColor(color); edge.setAlpha(alpha)
        painter.setPen(QPen(edge, max(.7, scale * fraction), Qt.SolidLine, Qt.RoundCap, Qt.RoundJoin))
        painter.drawRoundedRect(box, radius, radius)
    white = QColor('#f2fdff'); white.setAlpha(190)
    painter.setPen(QPen(white, max(.45, scale*.008)))
    painter.drawRoundedRect(box.adjusted(.4, .4, -.4, -.4), radius, radius)
    # Static soft light around the label, no animation or runtime shader dependency.
    glow = QColor(color); glow.setAlpha(65)
    for dx, dy in ((-1, 0), (1, 0), (0, -1), (0, 1)):
        text(painter, box.translated(dx, dy), label, glow, .71)
    text(painter, box, label, QColor('#f5fdff'), .71)
    painter.restore()


def neon_arrow(painter, box, label, ink):
    painter.save()
    dx, dy = ARROWS[label]; cx, cy = box.center().x(), box.center().y()
    r = min(box.width(), box.height()) * .34
    shape = QPolygonF([QPointF(cx+dx*r, cy+dy*r),
                      QPointF(cx-dx*r-dy*r, cy-dy*r+dx*r),
                      QPointF(cx-dx*r+dy*r, cy-dy*r-dx*r)])
    painter.setBrush(QColor(3, 7, 15, 220))
    for width, alpha in ((9, 12), (6, 32), (3.5, 95), (1.6, 245)):
        color=QColor(ink);color.setAlpha(alpha)
        painter.setPen(QPen(color, width, Qt.SolidLine, Qt.RoundCap, Qt.RoundJoin))
        painter.drawPolygon(shape)
    painter.restore()
