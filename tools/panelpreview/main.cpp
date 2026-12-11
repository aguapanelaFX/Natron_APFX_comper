// SOLVFX panel preview (development tool, not shipped).
//
// Renders sample properties panels with the same stylesheet files (mainstyle.qss + solvfx_modern_panels.qss),
// the same design tokens (Gui/SolvfxThemeTokens.h), the same shared painting code (Gui/SolvfxPaint.h) and the
// same bundled font as the app, then saves a PNG. The row layout follows KnobGuiContainerHelper / KnobGui in
// modern mode. The slider is a close copy of the app's slider drawing.
//
// usage: QT_QPA_PLATFORM=offscreen ./panelpreview <repo root> <out.png> [key=value ...]
//   scale=1.25  font=12  ticks=#6b6b6b  align=AlignRight  width=430  panels=write,read,grade,merge

#include <QApplication>
#include <QFile>
#include <QFontDatabase>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPainter>
#include <QPixmap>
#include <QPushButton>
#include <QScrollArea>
#include <QTabWidget>
#include <QToolButton>
#include <QTextStream>
#include <QVBoxLayout>
#include <QStyle>

#include <cmath>
#include <functional>
#include <vector>

#include "SolvfxThemeTokens.h"
#include "SolvfxPaint.h"
#include "SolvfxWrapRowLayout.h"

using namespace SolvfxTokens;

static double gScale = 1.;
static int gControlH = SolvfxTokens::kControlH;
static int gIconButton = SolvfxTokens::kIconButton;
static int gSmallIconButton = SolvfxTokens::kSmallIconButton;
static int gCheckBox = SolvfxTokens::kCheckBox;
static int gSliderH = SolvfxTokens::kSliderH;
static int gRowGap = SolvfxTokens::kRowGap;
static int gWidgetGap = SolvfxTokens::kWidgetGap;
static int gLabelGap = SolvfxTokens::kLabelGap;
static int gLabelColMin = SolvfxTokens::kLabelColMin;
static int gNumberMinW = SolvfxTokens::kNumberMinW;
static int gNumberMaxW = 60;
static QString gTicks = QString::fromUtf8(SolvfxTokens::kSliderNumbers);
static int px(double v) { return (int)std::lround(v * gScale); }

// ---- stand-ins with the app's class names, so the stylesheet selectors match (Natron--SpinBox, ...)
namespace Natron {
class DockablePanel : public QFrame
{
    Q_OBJECT
public:
    explicit DockablePanel(QWidget* p = 0) : QFrame(p) {}
};

class KnobClickableLabel : public QLabel
{
    Q_OBJECT
public:
    explicit KnobClickableLabel(const QString& t, QWidget* p = 0) : QLabel(t, p) {}
};

class LineEdit : public QLineEdit
{
    Q_OBJECT
public:
    explicit LineEdit(QWidget* p = 0) : QLineEdit(p) { setProperty("animation", 0); }
};

class SpinBox : public LineEdit
{
    Q_OBJECT
public:
    explicit SpinBox(QWidget* p = 0) : LineEdit(p) {}
};

class ComboBox : public QFrame
{
    Q_OBJECT
public:
    ComboBox(const QString& t, QWidget* p = 0) : QFrame(p), text(t) { setFixedHeight( px(gControlH) ); }
    QString text;
    int animation = 0;
    QSize minimumSizeHint() const override { return sizeHint(); }
    QSize sizeHint() const override
    {
        QFontMetrics fm(font());
        return QSize( std::max( px(kMenuMinW), fm.horizontalAdvance(text) + (int)std::ceil( SolvfxPaint::menuFieldExtraWidth(gScale) ) + 2 + fm.horizontalAdvance(QLatin1Char('x')) ), px(gControlH) );
    }
protected:
    void paintEvent(QPaintEvent*) override
    {
        QPainter p(this);
        const QRectF tr = SolvfxPaint::paintMenuField(p, QRectF( rect() ), animation, false, false, false, gScale);
        p.setPen( QColor( QString::fromUtf8(animation == 2 ? kKeyFg : kText) ) );
        p.drawText( tr.toRect(), Qt::AlignLeft | Qt::AlignVCenter, p.fontMetrics().elidedText(text, Qt::ElideRight, (int)tr.width()) );
    }
};

class AnimatedCheckBox : public QFrame
{
    Q_OBJECT
public:
    AnimatedCheckBox(bool c, QColor t, QWidget* p = 0) : QFrame(p), checked(c), tint(t) { setFixedSize( px(gCheckBox), px(gCheckBox) ); }
    bool checked;
    QColor tint;
protected:
    void paintEvent(QPaintEvent*) override
    {
        QPainter p(this);
        SolvfxPaint::paintCheckBox(p, QRectF( rect() ), checked, 0, tint, false, false, false);
    }
};

// copy of the app slider drawing (ScaleSliderQWidget): thin black track, grey ticks, dark numbers, tan handle
class ScaleSliderQWidget : public QWidget
{
    Q_OBJECT
public:
    ScaleSliderQWidget(double mn, double mx, double v, QWidget* p = 0) : QWidget(p), mn(mn), mx(mx), v(v)
    {
        setFixedHeight( px(gSliderH) );
        setMinimumWidth( px(kSliderMinW) );
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        f = font();
        f.setPointSizeF( std::max(6., f.pointSizeF() * 10. / 13. * 0.85) );
    }
    double mn, mx, v;
    QFont f;
    QSize sizeHint() const override { return QSize( px(150), px(gSliderH) ); }
protected:
    void paintEvent(QPaintEvent*) override
    {
        QPainter p(this);
        QFontMetrics fm(f);
        const double w = width();
        auto xOf = [&](double val) { return 4. + (val - mn) / (mx - mn) * (w - 8.); };
        const double lineY = height() - 1 - fm.height() - px(7) / 2.;
        p.setPen( QColor(0x12, 0x12, 0x12) );
        p.drawLine(QPointF(0, lineY), QPointF(w - 1, lineY));
        p.setFont(f);
        const int n = 4;
        for (int i = 0; i <= n; ++i) {
            const double val = mn + (mx - mn) * i / n;
            const double x = xOf(val);
            p.setPen( QPen(QColor( QString::fromUtf8(kSliderTicks) ), 1.2) );
            p.drawLine( QPointF(x, height() - 1 - fm.height()), QPointF(x, height() - 1 - fm.height() - px(7)) );
            const QString s = QString::number(val, 'g', 3);
            p.setPen( QColor(gTicks) );
            p.drawText( QPointF( x - fm.horizontalAdvance(s) / 2., height() - 1 - fm.descent() ), s );
        }
        const double hx = xOf(v);
        const QColor hc(0xa8, 0x90, 0x70);
        QRectF h( hx - px(4) / 2., height() - 1 - fm.height() / 2. - px(15), px(4), px(15) );
        p.fillRect(h, hc);
        p.setPen(Qt::black);
        p.drawLine( h.bottomLeft(), h.topLeft() );
        p.drawLine( h.topLeft(), h.topRight() );
        p.drawLine( h.topRight(), h.bottomRight() );
    }
};
} // namespace Natron

using namespace Natron;

// ---- row builder (KnobGuiContainerHelper + KnobGui::solvfxCompact in modern mode)
struct Page
{
    QGridLayout* grid;
    QWidget* parent;
    int row = 0;
};

static QPushButton*
iconButton(QWidget* parent, std::function<void(QPainter&, QRectF)> draw)
{
    QPixmap pm( px(gIconButton - 6) * 2, px(gIconButton - 6) * 2 );
    pm.fill(Qt::transparent);
    {
        QPainter p(&pm);
        p.setRenderHint(QPainter::Antialiasing, true);
        draw( p, QRectF( 0, 0, pm.width(), pm.height() ) );
    }
    pm.setDevicePixelRatio(2.);
    QPushButton* b = new QPushButton(QIcon(pm), QString(), parent);
    b->setProperty("solvfxIconButton", true);
    b->setFixedSize( px(gIconButton), px(gIconButton) );
    b->setIconSize( QSize( px(gIconButton - 6), px(gIconButton - 6) ) );

    return b;
}

static QPushButton*
animButton(QWidget* parent)
{
    QPixmap pm( px(28), px(28) );
    pm.fill(Qt::transparent);
    {
        QPainter cp(&pm);
        cp.setRenderHint(QPainter::Antialiasing, true);
        cp.setPen( QPen(QColor(0xd0, 0xd0, 0xd0), pm.width() / 11.) );
        QPainterPath c;
        const double W = pm.width();
        c.moveTo(W * 0.15, W * 0.82);
        c.cubicTo(W * 0.55, W * 0.82, W * 0.45, W * 0.18, W * 0.85, W * 0.18);
        cp.drawPath(c);
    }
    QPushButton* b = new QPushButton(QIcon(pm), QString(), parent);
    b->setProperty("solvfxIconButton", true);
    b->setFixedSize( px(gSmallIconButton), px(gSmallIconButton) );
    b->setIconSize( QSize( px(14), px(14) ) );

    return b;
}

static bool gWrapNext = false;   // the next row is a checkbox-only row (wraps like the app)

static QHBoxLayout*
newField(Page& pg, QWidget** container)
{
    QWidget* c = new QWidget(pg.parent);
    QHBoxLayout* l = gWrapNext ? new SolvfxWrapRowLayout(c) : new QHBoxLayout(c);
    gWrapNext = false;
    l->setContentsMargins( 0, 0, 0, px(gRowGap) );
    l->setSpacing( px(gWidgetGap) );
    l->setAlignment(Qt::AlignLeft);
    *container = c;

    return l;
}

static void
addRow(Page& pg, const QString& label, std::function<void(QHBoxLayout*, QWidget*)> fill, bool stretch = true)
{
    QWidget* fc;
    QHBoxLayout* fl = newField(pg, &fc);
    fill(fl, fc);
    if (stretch) {
        fl->addStretch();
    }
    if ( label.isEmpty() ) {
        pg.grid->addWidget(fc, pg.row, 1, 1, 1);
    } else {
        QWidget* lc = new QWidget(pg.parent);
        lc->setSizePolicy(QSizePolicy::Minimum, QSizePolicy::Preferred);
        QHBoxLayout* ll = new QHBoxLayout(lc);
        ll->setContentsMargins( 0, 0, 0, px(gRowGap) );
        ll->addWidget( new KnobClickableLabel(label, lc) );
        pg.grid->addWidget(lc, pg.row, 0, 1, 1, Qt::AlignRight);
        pg.grid->addWidget(fc, pg.row, 1, 1, 1);
    }
    ++pg.row;
}

static void
number(Page& pg, const QString& label, const QString& val, bool slider = false, double mn = 0., double mx = 1., double v = 0., bool anim = true)
{
    addRow(pg, label, [&](QHBoxLayout* l, QWidget* c) {
        SpinBox* s = new SpinBox(c);
        s->setText(val);
        s->setFixedHeight( px(gControlH) );
        s->setMinimumWidth( px(gNumberMinW) );
        s->setMaximumWidth( px(gNumberMaxW) );
        l->addWidget(s);
        if (slider) {
            l->addWidget(new ScaleSliderQWidget(mn, mx, v, c), 1);
        }
        if (anim) {
            l->addWidget( animButton(c) );
        }
    }, !slider);
}

static void
numbers(Page& pg, const QString& label, const QStringList& vals)
{
    addRow(pg, label, [&](QHBoxLayout* l, QWidget* c) {
        for (const QString& v : vals) {
            SpinBox* s = new SpinBox(c);
            s->setText(v);
            s->setFixedHeight( px(gControlH) );
            s->setMinimumWidth( px(gNumberMinW) );
            s->setMaximumWidth( px(gNumberMaxW) );
            l->addWidget(s);
        }
        l->addWidget( animButton(c) );
    });
}


// colour knob row like KnobGuiColor: value + slider (or split r g b a fields) + swatch + colour wheel + "4" + curve
static QPixmap
wheelPixmap(int sz)
{
    QImage img(sz, sz, QImage::Format_ARGB32_Premultiplied);
    img.fill(Qt::transparent);
    QPainter wp(&img);
    wp.setRenderHint(QPainter::Antialiasing, true);
    QConicalGradient cg(sz / 2., sz / 2., 0.);
    for (int i = 0; i <= 6; ++i) {
        cg.setColorAt( i / 6., QColor::fromHsvF( (i % 6) / 6., 0.81 * 0.7, 0.9 ) );
    }
    const double m = sz * 0.12;
    wp.setPen( QPen(QColor(0x1a, 0x1a, 0x1a), sz / 18.) );
    wp.setBrush(cg);
    wp.drawEllipse( QRectF(m, m, sz - 2 * m, sz - 2 * m) );
    wp.setPen(Qt::NoPen);
    wp.setBrush( QColor(255, 255, 255, 120) );
    const double c = sz * 0.2;
    wp.drawEllipse( QRectF(sz / 2. - c, sz / 2. - c, 2 * c, 2 * c) );
    wp.end();

    return QPixmap::fromImage(img);
}

static void
colorRow(Page& pg, const QString& label, const QStringList& vals, double mn, double mx, double v, const QColor& swatch)
{
    const bool split = vals.size() > 1;
    addRow(pg, label, [&](QHBoxLayout* l, QWidget* c) {
        const char* const ch[] = { "r", "g", "b", "a" };
        for (int i = 0; i < vals.size(); ++i) {
            SpinBox* s = new SpinBox(c);
            s->setText(vals[i]);
            s->setFixedHeight( px(gControlH) );
            s->setMinimumWidth( split ? px(26) : px(gNumberMinW) ); // like KnobGuiValue: split fields min 26
            s->setMaximumWidth( split ? QWIDGETSIZE_MAX : px(gNumberMaxW) );
            if (split && ch[i][0]) {
                s->setProperty("channel", QString::fromUtf8(ch[i]));
            }
            l->addWidget(s, split ? 1 : 0);
        }
        if (!split) {
            l->addWidget(new ScaleSliderQWidget(mn, mx, v, c), 1);
        }
        QLabel* sw = new QLabel(c);
        sw->setFixedSize( px(gIconButton - 4), px(gIconButton - 4) );
        sw->setStyleSheet( QString::fromUtf8("background: %1; border: 1px solid #141414; border-radius: 2px;").arg( swatch.name() ) );
        l->addWidget(sw);
        QToolButton* wb = new QToolButton(c);
        wb->setIcon( QIcon( wheelPixmap( px(36) ) ) );
        wb->setProperty("solvfxIconButton", true);
        wb->setFixedSize( px(gIconButton), px(gIconButton) );
        wb->setIconSize( QSize( px(gIconButton - 4), px(gIconButton - 4) ) );
        l->addWidget(wb);
        QPushButton* d = new QPushButton(QString::fromUtf8("4"), c);
        d->setProperty("solvfxSmallTextButton", true);
        d->setCheckable(true);
        d->setChecked(split);
        d->setFixedSize( px(gIconButton), px(gIconButton) );
        l->addWidget(d);
        l->addWidget( animButton(c) );
    }, false);
}

static void
menu(Page& pg, const QString& label, const QString& val, std::function<void(QHBoxLayout*, QWidget*)> more = nullptr)
{
    addRow(pg, label, [&](QHBoxLayout* l, QWidget* c) {
        l->addWidget( new ComboBox(val, c) );
        if (more) {
            more(l, c);
        }
    });
}

static void
file(Page& pg, const QString& label, const QString& val, bool reload)
{
    addRow(pg, label, [&](QHBoxLayout* l, QWidget* c) {
        LineEdit* e = new LineEdit(c);
        e->setText(val);
        e->setPlaceholderText( QString::fromUtf8("File path...") );
        e->setFixedHeight( px(gControlH) );
        l->addWidget(e, 1);
        l->addWidget( iconButton(c, [](QPainter& p, QRectF r) {     // folder
            p.setPen(Qt::NoPen);
            p.setBrush( QColor(0xc8, 0xc8, 0xc8) );
            QPainterPath f;
            f.addRoundedRect( r.adjusted(r.width() * 0.1, r.height() * 0.3, -r.width() * 0.1, -r.height() * 0.15), 2, 2 );
            f.addRoundedRect( QRectF( r.left() + r.width() * 0.1, r.top() + r.height() * 0.2, r.width() * 0.35, r.height() * 0.2 ), 2, 2 );
            p.drawPath(f);
        }) );
        if (reload) {
            l->addWidget( iconButton(c, [](QPainter& p, QRectF r) {  // reload arc
                QPen pen( QColor(0xc8, 0xc8, 0xc8), r.width() / 9. );
                pen.setCapStyle(Qt::RoundCap);
                p.setPen(pen);
                p.drawArc( r.adjusted(r.width() * 0.2, r.height() * 0.2, -r.width() * 0.2, -r.height() * 0.2), 60 * 16, 290 * 16 );
            }) );
        }
    }, false);
}

static void
checks(Page& pg, const QList<QPair<QString, bool> >& items, const QList<QColor>& tints = QList<QColor>())
{
    gWrapNext = true;
    addRow(pg, QString(), [&](QHBoxLayout* l, QWidget* c) {
        for (int i = 0; i < items.size(); ++i) {
            l->addWidget( new AnimatedCheckBox( items[i].second, i < tints.size() ? tints[i] : QColor(), c ) );
            l->addSpacing( px(2) );
            KnobClickableLabel* lb = new KnobClickableLabel(items[i].first, c);
            lb->setMinimumWidth( lb->sizeHint().width() );
            l->addWidget(lb);
        }
    });
}

static void
buttons(Page& pg, const QStringList& texts)
{
    addRow(pg, QString(), [&](QHBoxLayout* l, QWidget* c) {
        for (const QString& t : texts) {
            QPushButton* b = new QPushButton(t, c);
            b->setFixedHeight( px(gControlH) );
            l->addWidget(b);
        }
    });
}

static void
section(Page& pg, const QString& title)
{
    QWidget* fc;
    QHBoxLayout* fl = newField(pg, &fc);
    fl->setContentsMargins( 0, px(kSectionTop), 0, px(kSectionBottom) );
    fl->setSpacing( px(8) );
    if ( !title.isEmpty() ) {
        KnobClickableLabel* t = new KnobClickableLabel(title, fc);
        QFont f = t->font();
        f.setBold(true);
        t->setFont(f);
        fl->addWidget(t);
    }
    QFrame* line = new QFrame(fc);
    line->setObjectName( QString::fromUtf8("SolvfxKnobDivider") );
    line->setFrameShape(QFrame::NoFrame);
    line->setFixedHeight(1);
    line->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    line->setStyleSheet( QString::fromUtf8("QFrame#SolvfxKnobDivider { background-color: %1; border: none; }").arg( QString::fromUtf8(kDivider) ) );
    fl->addWidget(line, 1);
    pg.grid->addWidget(fc, pg.row, 0, 1, 2);
    ++pg.row;
}

// ---- a properties panel: header + tabs + one page
static int gWidth = 430;

static QWidget*
panel(const QString& name, std::function<void(Page&)> build)
{
    DockablePanel* dp = new DockablePanel;
    dp->setFixedWidth( px(gWidth) );
    QVBoxLayout* v = new QVBoxLayout(dp);
    v->setContentsMargins(0, 0, 0, 0);
    v->setSpacing(0);

    QFrame* header = new QFrame(dp); // a QFrame like the app, so the stylesheet background paints
    header->setObjectName( QString::fromUtf8("SolvfxPanelHeader") );
    QHBoxLayout* hl = new QHBoxLayout(header);
    hl->setContentsMargins( px(5), px(3), px(5), px(3) );
    hl->setSpacing( px(4) );
    LineEdit* n = new LineEdit(header);
    n->setText(name);
    n->setFixedHeight( px(gControlH) );
    hl->addWidget(n, 1);
    // header buttons like the app: colour swatch, help, revert, float, close
    {
        QFrame* sw = new QFrame(header);
        sw->setFixedSize( px(16), px(16) );
        sw->setStyleSheet( QString::fromUtf8("background: #c8c8c8; border: 1px solid #141414; border-radius: 2px;") );
        hl->addWidget(sw);
        const char* const glyph[] = { "?", "\u21b6", "\u29c9", "\u2715" };
        for (int i = 0; i < 4; ++i) {
            QPushButton* b = new QPushButton(QString::fromUtf8(glyph[i]), header);
            b->setProperty("solvfxIconButton", true);
            b->setFixedSize( px(gIconButton), px(gIconButton) );
            hl->addWidget(b);
        }
    }
    v->addWidget(header);

    QTabWidget* tabs = new QTabWidget(dp);
    QWidget* page = new QWidget;
    QGridLayout* grid = new QGridLayout(page);
    grid->setColumnStretch(1, 1);
    grid->setSpacing(0);
    grid->setContentsMargins( px(kMarginL), px(kMarginT), px(kMarginR), px(kMarginB) );
    grid->setHorizontalSpacing( px(gLabelGap) );
    grid->setColumnMinimumWidth( 0, px(gLabelColMin) );
    Page pg{grid, page};
    build(pg);
    grid->setRowStretch(pg.row, 1);
    // like the app: the page sits in a scroll area (a row wider than the panel scrolls instead of clipping)
    QScrollArea* sa = new QScrollArea;
    sa->setWidgetResizable(true);
    page->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    sa->setWidget(page);
    tabs->addTab( sa, QString::fromUtf8("Controls") );
    tabs->addTab( new QWidget, QString::fromUtf8("Node") );
    tabs->addTab( new QWidget, QString::fromUtf8("Info") );
    v->addWidget(tabs, 1);

    // Revert / Cancel / Close (floating properties windows), like DockablePanel::solvfxShowBottomBar
    QWidget* bar = new QWidget(dp);
    bar->setObjectName( QString::fromUtf8("solvfxBottomBar") );
    bar->setAttribute(Qt::WA_StyledBackground, true);
    QHBoxLayout* bl = new QHBoxLayout(bar);
    bl->setContentsMargins( px(10), px(7), px(10), px(7) );
    bl->setSpacing( px(6) );
    bl->addStretch();
    for (const char* t : { "Revert", "Cancel", "Close" }) {
        QPushButton* b = new QPushButton(QString::fromUtf8(t), bar);
        b->setFixedHeight( px(kBottomButtonH) );
        b->setMinimumWidth( px(kBottomButtonW) );
        bl->addWidget(b);
    }
    v->addWidget(bar);

    return dp;
}

static QString
readFile(const QString& path)
{
    QFile f(path);
    if ( !f.open(QIODevice::ReadOnly | QIODevice::Text) ) {
        return QString();
    }
    QTextStream in(&f);

    return in.readAll();
}

int
main(int argc, char** argv)
{
    if (argc < 3) {
        return 1;
    }
    int fontPt = kFontPt;
    QString align = QString::fromUtf8(kNumberAlign);
    QStringList which = { QString::fromUtf8("write"), QString::fromUtf8("read"), QString::fromUtf8("grade"), QString::fromUtf8("merge") };
    for (int i = 3; i < argc; ++i) {
        const QString a = QString::fromLocal8Bit(argv[i]);
        const QString k = a.section(QLatin1Char('='), 0, 0), v = a.section(QLatin1Char('='), 1);
        if ( k == QString::fromUtf8("scale") ) { gScale = v.toDouble(); }
        else if ( k == QString::fromUtf8("font") ) { fontPt = v.toInt(); }
        else if ( k == QString::fromUtf8("ticks") ) { gTicks = v; }
        else if ( k == QString::fromUtf8("align") ) { align = v; }
        else if ( k == QString::fromUtf8("width") ) { gWidth = v.toInt(); }
        else if ( k == QString::fromUtf8("panels") ) { which = v.split(QLatin1Char(',')); }
        else if ( k == QString::fromUtf8("control") ) { gControlH = gIconButton = v.toInt(); gSliderH = v.toInt(); gCheckBox = std::min(18, v.toInt()); gSmallIconButton = std::min(18, v.toInt()); }
        else if ( k == QString::fromUtf8("rowgap") ) { gRowGap = v.toInt(); }
        else if ( k == QString::fromUtf8("numberw") ) { gNumberMaxW = v.toInt(); }
    }
    if (gScale != 1.) {
        qputenv( "QT_SCALE_FACTOR", QByteArray::number(gScale) );
        gScale = 1.; // Qt scales everything (like the app on a high-DPI screen)
    }
    QApplication app(argc, argv);
    const QString root = QString::fromLocal8Bit(argv[1]);

    // same font and stylesheet as the app (Gui::loadStyleSheet, default colours, 13 pt)
    QFontDatabase::addApplicationFont( root + QString::fromUtf8("/Gui/Resources/Fonts/SourceSans3-Regular.ttf") );
    QFontDatabase::addApplicationFont( root + QString::fromUtf8("/Gui/Resources/Fonts/SourceSans3-Bold.ttf") );
    QFontDatabase::addApplicationFont( root + QString::fromUtf8("/Gui/Resources/Fonts/SourceSans3-Semibold.ttf") );
    auto c = [](double r, double g, double b) { return QColor( (int)(r * 255.999), (int)(g * 255.999), (int)(b * 255.999) ).name(); };
    QString qss = QString::fromUtf8("QWidget { font-family: \"%1\"; font-size: %2pt; }\n").arg( QString::fromUtf8("Source Sans 3") ).arg(13);
    qss += readFile( root + QString::fromUtf8("/Gui/Resources/Stylesheets/mainstyle.qss") );
    qss = qss.arg( c(0.95, 0.54, 0.) ).arg( c(0.19, 0.19, 0.19) ).arg( c(0.28, 0.28, 0.28) ).arg( c(0.12, 0.12, 0.12) )
             .arg( c(0.78, 0.78, 0.78) ).arg( c(0.34, 0.46, 0.6) ).arg( c(0.08, 0.38, 0.97) ).arg( c(0., 0., 0.) )
             .arg( c(0.7, 0.78, 0.39) ).arg( c(0.6, 0.6, 0.6) ).arg( c(1., 0.75, 0.47) );
    QString modern = readFile( root + QString::fromUtf8("/Gui/Resources/Stylesheets/solvfx_modern_panels.qss") );
    int n = 0;
    const Token* t = tokens(&n);
    modern.replace( QString::fromUtf8("@number-align@"), align );
    modern.replace( QString::fromUtf8("@control-h@"), QString::number(gControlH) + QString::fromUtf8("px") );
    modern.replace( QString::fromUtf8("@icon-button@"), QString::number(gIconButton) + QString::fromUtf8("px") );
    for (int i = 0; i < n; ++i) {
        modern.replace( QLatin1Char('@') + QString::fromUtf8(t[i].name) + QLatin1Char('@'),
                        t[i].px >= 0 ? QString::number(t[i].px) + QString::fromUtf8("px") : QString::fromUtf8(t[i].text) );
    }
    // same extra rules as SolvfxTheme::modernPanelsStyleSheet()
    modern += QString::fromUtf8("\nNatron--DockablePanel QWidget { font-size: %1pt; }\n"
                                "Natron--DockablePanel QTabBar::tab { font-size: %2pt; }\n").arg(fontPt).arg(kTabFontPt);
    app.setStyleSheet(qss + modern);

    const QColor red(0xd3, 0x3a, 0x3a), green(0x2f, 0xa8, 0x4f), blue(0x55, 0x77, 0xff), alpha(0xc8, 0xc8, 0xc8);

    QWidget* write = panel(QString::fromUtf8("Write1"), [&](Page& pg) {
        checks(pg, { {QString::fromUtf8("R"), true}, {QString::fromUtf8("G"), true}, {QString::fromUtf8("B"), true}, {QString::fromUtf8("A"), false} },
               { red, green, blue, alpha });
        file(pg, QString::fromUtf8("file"), QString(), false);
        menu(pg, QString::fromUtf8("format type"), QString::fromUtf8("Input Format"));
        section(pg, QString::fromUtf8("Output Transform"));
        menu(pg, QString::fromUtf8("input premult"), QString::fromUtf8("PreMultiplied"), [](QHBoxLayout* l, QWidget* c) {
            QPushButton* b = new QPushButton(QString::fromUtf8("Clip Info..."), c);
            b->setFixedHeight( px(gControlH) );
            l->addWidget(b);
        });
        menu(pg, QString::fromUtf8("input colorspace"), QString::fromUtf8("ACES/ACES - ACEScg"));
        menu(pg, QString::fromUtf8("file colorspace"), QString::fromUtf8("ACES/ACES - ACEScg"));
        section(pg, QString());
        menu(pg, QString::fromUtf8("frame range"), QString::fromUtf8("Project frame range"));
        number(pg, QString::fromUtf8("frame increment"), QString::fromUtf8("1"), false, 0, 1, 0, false);
        checks(pg, { {QString::fromUtf8("read back file"), false} });
        section(pg, QString::fromUtf8("OCIO"));
        file(pg, QString::fromUtf8("OCIO config file"), QString::fromUtf8("[OCIO]config.ocio"), false);
        buttons(pg, { QString::fromUtf8("OCIO config help...") });
        section(pg, QString());
        buttons(pg, { QString::fromUtf8("Render") });
    });

    QWidget* read = panel(QString::fromUtf8("Read1"), [&](Page& pg) {
        file(pg, QString::fromUtf8("file"), QString::fromUtf8("C:/Users/JoRM/Desktop/dogAtSpace.png"), true);
        addRow(pg, QString::fromUtf8("frame range"), [](QHBoxLayout* l, QWidget* c) {
            for (int i = 0; i < 2; ++i) {
                SpinBox* s = new SpinBox(c);
                s->setText( QString::fromUtf8("1") );
                s->setFixedHeight( px(gControlH) );
                s->setMinimumWidth( px(gNumberMinW) );
                s->setMaximumWidth( px(50) );
                l->addWidget(s);
                l->addWidget( new ComboBox(QString::fromUtf8("Hold"), c) );
            }
        });
        menu(pg, QString::fromUtf8("missing frames"), QString::fromUtf8("Error"));
        addRow(pg, QString::fromUtf8("frame"), [](QHBoxLayout* l, QWidget* c) {
            l->addWidget( new ComboBox(QString::fromUtf8("Starting Time"), c) );
            SpinBox* s = new SpinBox(c);
            s->setText( QString::fromUtf8("1") );
            s->setFixedHeight( px(gControlH) );
            s->setMinimumWidth( px(gNumberMinW) );
            s->setMaximumWidth( px(50) );
            l->addWidget(s);
        });
        file(pg, QString::fromUtf8("proxy file"), QString(), false);
        menu(pg, QString::fromUtf8("file premult"), QString::fromUtf8("Opaque"));
        menu(pg, QString::fromUtf8("output premult"), QString::fromUtf8("Opaque"));
        menu(pg, QString::fromUtf8("output components"), QString::fromUtf8("RGB"));
        addRow(pg, QString::fromUtf8("frame rate"), [](QHBoxLayout* l, QWidget* c) {
            SpinBox* s = new SpinBox(c);
            s->setText( QString::fromUtf8("24.0") );
            s->setFixedHeight( px(gControlH) );
            s->setMinimumWidth( px(gNumberMinW) );
            s->setMaximumWidth( px(gNumberMaxW) );
            l->addWidget(s);
            l->addWidget(new ScaleSliderQWidget(0, 50, 24, c), 1);
            l->addWidget( new AnimatedCheckBox(false, QColor(), c) );
            l->addWidget( new KnobClickableLabel(QString::fromUtf8("custom FPS"), c) );
        }, false);
        buttons(pg, { QString::fromUtf8("File Info..."), QString::fromUtf8("Reload") });
        menu(pg, QString::fromUtf8("decoder"), QString::fromUtf8("Default"));
        section(pg, QString::fromUtf8("Decoder Options"));
        buttons(pg, { QString::fromUtf8("libpng Info...") });
        file(pg, QString::fromUtf8("OCIO config file"), QString::fromUtf8("[OCIO]config.ocio"), false);
        menu(pg, QString::fromUtf8("file colorspace"), QString::fromUtf8("Utility/Utility - sRGB - Texture"));
        menu(pg, QString::fromUtf8("output colorspace"), QString::fromUtf8("ACES/ACES - ACEScg"));
        buttons(pg, { QString::fromUtf8("OCIO config help...") });
    });

    QWidget* grade = panel(QString::fromUtf8("Grade1"), [&](Page& pg) {
        gWrapNext = true;
        addRow(pg, QString::fromUtf8("channels"), [&](QHBoxLayout* l, QWidget* c) {
            ComboBox* cm = new ComboBox(QString::fromUtf8("rgb"), c);
            cm->setFixedWidth( px(kLayerMenuW) );
            l->addWidget(cm);
            const QList<QColor> ts = { red, green, blue, alpha };
            const char* const nm[] = { "red", "green", "blue", "alpha" };
            for (int i = 0; i < 4; ++i) {
                l->addWidget( new AnimatedCheckBox(i < 3, ts[i], c) );
                l->addWidget( new KnobClickableLabel(QString::fromUtf8(nm[i]), c) );
            }
        });
        colorRow(pg, QString::fromUtf8("blackpoint"), { QString::fromUtf8("0") }, -1, 1, 0, Qt::black);
        colorRow(pg, QString::fromUtf8("whitepoint"), { QString::fromUtf8("1") }, 0, 4, 1, Qt::white);
        colorRow(pg, QString::fromUtf8("lift"), { QString::fromUtf8("0") }, -1, 1, 0, Qt::black);
        colorRow(pg, QString::fromUtf8("gain"), { QString::fromUtf8("1.0"), QString::fromUtf8("1.0"), QString::fromUtf8("1.0"), QString::fromUtf8("1.0") }, 0, 4, 1, Qt::white);
        colorRow(pg, QString::fromUtf8("multiply"), { QString::fromUtf8("1") }, 0, 4, 1, Qt::white);
        colorRow(pg, QString::fromUtf8("offset"), { QString::fromUtf8("0") }, -1, 1, 0, Qt::black);
        colorRow(pg, QString::fromUtf8("gamma"), { QString::fromUtf8("1") }, 0.2, 5, 1, Qt::white);
        checks(pg, { {QString::fromUtf8("reverse"), false}, {QString::fromUtf8("black clamp"), true}, {QString::fromUtf8("white clamp"), false} });
        section(pg, QString());
        addRow(pg, QString::fromUtf8("mask"), [](QHBoxLayout* l, QWidget* c) {
            l->addWidget( new AnimatedCheckBox(false, QColor(), c) );
            { ComboBox* mm = new ComboBox(QString::fromUtf8("none"), c); mm->setMinimumWidth( px(kMaskMenuMinW) ); mm->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed); l->addWidget(mm, 1); }
            l->addWidget( new AnimatedCheckBox(false, QColor(), c) );
            l->addWidget( new KnobClickableLabel(QString::fromUtf8("invert"), c) );
        });
        addRow(pg, QString::fromUtf8("(un)premult by"), [](QHBoxLayout* l, QWidget* c) {
            l->addWidget( new AnimatedCheckBox(false, QColor(), c) );
            { ComboBox* mm = new ComboBox(QString::fromUtf8("rgba.alpha"), c); mm->setMinimumWidth( px(kMaskMenuMinW) ); mm->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed); l->addWidget(mm, 1); }
        });
        number(pg, QString::fromUtf8("mix"), QString::fromUtf8("1"), true, 0, 1, 1);
    });

    // Merge as SOLVFX lays it out (Engine/Node.cpp solvfx Merge rows)
    QWidget* merge = panel(QString::fromUtf8("Merge1"), [&](Page& pg) {
        gWrapNext = true;
        addRow(pg, QString::fromUtf8("operation"), [&](QHBoxLayout* l, QWidget* c) {
            l->addWidget( new ComboBox(QString::fromUtf8("over"), c) );
            l->addWidget( new AnimatedCheckBox(false, QColor(), c) );
            l->addWidget( new KnobClickableLabel(QString::fromUtf8("alpha masking"), c) );
        });
        menu(pg, QString::fromUtf8("set bbox to"), QString::fromUtf8("Union"));
        section(pg, QString());
        const QList<QColor> ts = { red, green, blue, alpha };
        const char* const nm[] = { "red", "green", "blue", "alpha" };
        const char* const rows[] = { "A channels", "B channels", "output" };
        for (int r = 0; r < 3; ++r) {
            gWrapNext = true;
            addRow(pg, QString::fromUtf8(rows[r]), [&](QHBoxLayout* l, QWidget* c) {
                ComboBox* cm = new ComboBox(QString::fromUtf8("rgba"), c);
                cm->setFixedWidth( px(kLayerMenuW) );
                l->addWidget(cm);
                for (int i = 0; i < 4; ++i) {
                    l->addWidget( new AnimatedCheckBox(true, ts[i], c) );
                    l->addWidget( new KnobClickableLabel(QString::fromUtf8(nm[i]), c) );
                }
            });
        }
        checks(pg, { {QString::fromUtf8("all layers"), false} });
        section(pg, QString());
        addRow(pg, QString::fromUtf8("mask"), [](QHBoxLayout* l, QWidget* c) {
            l->addWidget( new AnimatedCheckBox(false, QColor(), c) );
            { ComboBox* mm = new ComboBox(QString::fromUtf8("none"), c); mm->setMinimumWidth( px(kMaskMenuMinW) ); mm->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed); l->addWidget(mm, 1); }
            l->addWidget( new AnimatedCheckBox(false, QColor(), c) );
            l->addWidget( new KnobClickableLabel(QString::fromUtf8("invert"), c) );
        });
        number(pg, QString::fromUtf8("mix"), QString::fromUtf8("1"), true, 0, 1, 1);
    });

    QWidget board;
    board.setObjectName( QString::fromUtf8("board") );
    board.setStyleSheet( QString::fromUtf8("QWidget#board { background: #1e1e1e; }") );
    QHBoxLayout* bl = new QHBoxLayout(&board);
    bl->setContentsMargins(16, 16, 16, 16);
    bl->setSpacing(16);
    const QList<QPair<QString, QWidget*> > all = { {QString::fromUtf8("write"), write}, {QString::fromUtf8("read"), read},
                                                   {QString::fromUtf8("grade"), grade}, {QString::fromUtf8("merge"), merge} };
    for (const auto& w : all) {
        if ( which.contains(w.first) ) {
            w.second->setParent(&board);
            bl->addWidget(w.second, 0, Qt::AlignTop);
        } else {
            delete w.second;
        }
    }
    board.adjustSize();
    board.resize( board.sizeHint() );
    board.show();
    app.processEvents();
    QPixmap shot = board.grab();
    shot.save( QString::fromLocal8Bit(argv[2]) );

    return 0;
}

#include "main.moc"
