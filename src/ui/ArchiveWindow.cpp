#include "ArchiveWindow.h"
#include "notes_dialog.h"
#include "theme/dark_style.h"
#include "theme/magpie_shell.h"
#include "theme/segmented_tabs.h"
#include "theme/typography.h"
#include "theme/layout_metrics.h"
#include <QApplication>
#include <QCloseEvent>
#include <QClipboard>
#include <QComboBox>
#include <QDesktopServices>
#include <QDragEnterEvent>
#include <QFileDialog>
#include <QFileInfo>
#include <QGridLayout>
#include <QLineEdit>
#include <QListWidget>
#include <QMimeData>
#include <QMessageBox>
#include <QPainterPath>
#include <QProgressBar>
#include <QScreen>
#include <QScopedValueRollback>
#include <QScrollArea>
#include <QScrollBar>
#include <QSettings>
#include <QSet>
#include <QShortcut>
#include <QSignalBlocker>
#include <QStyledItemDelegate>
#include <QStyleFactory>
#include <QStyleOptionComboBox>
#include <QSystemTrayIcon>
#include <QTimer>
#include <QWindow>
#ifdef Q_OS_WIN
#include <dwmapi.h>
#endif
#include <cmath>

namespace theme = desktop::theme;
namespace {
QString Q(const std::wstring& text) { return QString::fromStdWString(text); }
enum ItemRole { Detail = Qt::UserRole + 1, Badge, Ink, Path, PasswordValue, SearchText, RunningTask };
constexpr int PasswordRowHeight = 36;
constexpr int QueueRowHeight = 66;
constexpr int TaskRowHeight = 36;
QColor MagpieAccent() { return QColor("#a5b4fc"); }

QString ShellStyle() {
    return QStringLiteral(R"(
        QFrame#topNavigation { border: 0; }
        QPushButton[navItem="true"], QPushButton[navItem="true"]:checked,
        QPushButton[navItem="true"]:hover, QPushButton[navItem="true"]:focus {
            background: transparent; border: 0;
        }
        QToolButton[shellTool="true"] { background: transparent; border: 0; padding: 0; }
        QToolButton[shellTool="true"]:hover, QToolButton[shellTool="true"]:checked { background: #2d2d33; }
        QToolButton[shellTool="true"]:focus { border: 0; }
        QToolButton#updateBadge { background:#323347; color:#b8c2ff; border:none; font-weight:600; padding:4px 8px; border-radius:7px; }
        QToolButton#updateBadge:hover { background:#40435a; }
        QPushButton#startExtraction, QPushButton#startCompression { min-height: 32px; }
        QLineEdit { placeholder-text-color: #92929e; }
        QScrollBar[scrollable="false"]::handle { background: transparent; }
    )");
}

QLabel* Label(const QString& text, bool muted = false, bool title = false) {
    auto* label = new QLabel(text);
    label->setTextFormat(Qt::PlainText);
    if (muted) label->setProperty("muted", true);
    if (title) label->setProperty("cardTitle", true);
    return label;
}
QPushButton* Button(const QString& text, const char* name, bool primary = false) {
    auto* button = new QPushButton(text);
    button->setObjectName(QString::fromLatin1(name));
    button->setCursor(Qt::ArrowCursor);
    button->setAccessibleName(text);
    if (primary) button->setProperty("primary", true);
    return button;
}
QLineEdit* Edit(const char* name, const QString& placeholder, bool secret = false) {
    auto* edit = new QLineEdit;
    edit->setObjectName(QString::fromLatin1(name));
    edit->setPlaceholderText(placeholder);
    edit->setAccessibleName(placeholder);
    edit->setMinimumWidth(130);
    edit->setClearButtonEnabled(!secret);
    if (secret) { edit->setEchoMode(QLineEdit::Password); edit->setMaxLength(1024); }
    return edit;
}
class ComboBox final : public QComboBox {
protected:
    void paintEvent(QPaintEvent* event) override {
        QComboBox::paintEvent(event);
        QStyleOptionComboBox option; initStyleOption(&option);
        const auto arrow = style()->subControlRect(QStyle::CC_ComboBox, &option, QStyle::SC_ComboBoxArrow, this);
        const QPointF center = QRectF(arrow).center();
        QPainter painter(this); painter.setRenderHint(QPainter::Antialiasing);
        painter.setPen(QPen(isEnabled() ? theme::MutedColor(this) : QColor("#56565f"), 1.2, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        painter.drawPolyline(QPolygonF{center + QPointF(-2.5, -1), center + QPointF(0, 1.5), center + QPointF(2.5, -1)});
    }
};
desktop::SegmentedTabBar* Segments(const char* name, const QStringList& items) {
    auto* segments = new desktop::SegmentedTabBar;
    segments->setObjectName(QString::fromLatin1(name));
    segments->setAccessibleName(QString::fromLatin1(name));
    for (const auto& item : items) segments->addTab(item);
    segments->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);
    return segments;
}
QFrame* Card(bool compact = false) {
    auto* card = new QFrame;
    card->setProperty("settingsCard", true);
    card->setProperty("compactRows", compact);
    auto* layout = new QVBoxLayout(card);
    layout->setContentsMargins(1, 1, 1, 1);
    layout->setSpacing(0);
    return card;
}
QFrame* Row(QFrame* card, const QString& title, const QString& description, QWidget* control, bool last = false) {
    auto* row = new QFrame;
    row->setProperty("settingsRow", true);
    row->setProperty("searchText", title + ' ' + description);
    if (last) row->setProperty("settingsLastRow", true);
    const bool compact = card->property("compactRows").toBool();
    if (!compact) row->setMinimumHeight(description.isEmpty() ? 54 : 67);
    auto* layout = new QHBoxLayout(row);
    layout->setContentsMargins(14, compact ? 7 : 13, 14, compact ? 7 : 13);
    layout->setSpacing(12);
    auto* labels = new QVBoxLayout;
    labels->setSpacing(2);
    auto* name = Label(title, false, true);
    name->setFont(desktop::type::RowTitle());
    name->setMinimumHeight(20);
    auto* field = qobject_cast<QLineEdit*>(control);
    if (!field) field = control->findChild<QLineEdit*>();
    name->setBuddy(field ? field : control);
    if (field) field->setAccessibleName(title);
    control->setAccessibleName(title);
    labels->addWidget(name);
    if (!description.isEmpty()) {
        auto* note = Label(description);
        note->setProperty("settingDescription", true);
        note->setMinimumHeight(18);
        note->setWordWrap(true);
        labels->addWidget(note);
    }
    const bool expanding = control->sizePolicy().horizontalPolicy() == QSizePolicy::Expanding;
    if (expanding) name->setMinimumWidth(76);
    layout->addLayout(labels, expanding ? 0 : 1);
    layout->setAlignment(labels, Qt::AlignVCenter);
    layout->addWidget(control, expanding ? 1 : 0);
    static_cast<QVBoxLayout*>(card->layout())->addWidget(row);
    return row;
}
QWidget* WithBrowse(QLineEdit* edit, QPushButton* browse) {
    auto* widget = new QWidget;
    widget->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    auto* row = new QHBoxLayout(widget);
    row->setContentsMargins(0, 0, 0, 0);
    row->setSpacing(8); row->addWidget(edit, 1); row->addWidget(browse);
    return widget;
}
QWidget* Empty(const QString& title) {
    auto* widget = new QWidget;
    auto* layout = new QVBoxLayout(widget);
    layout->setContentsMargins(18, 20, 18, 20);
    layout->setSpacing(7); layout->addStretch();
    auto* headline = Label(title, false, true); headline->setAlignment(Qt::AlignCenter);
    layout->addWidget(headline); layout->addStretch();
    return widget;
}
QWidget* Page(QVBoxLayout*& layout, const char* name) {
    auto* widget = new QWidget;
    widget->setObjectName(QString::fromLatin1(name));
    layout = new QVBoxLayout(widget);
    layout->setContentsMargins(0, 0, 0, 10);
    layout->setSpacing(14);
    return widget;
}
class ArchiveDelegate final : public QStyledItemDelegate {
public:
    explicit ArchiveDelegate(QObject* parent, const ArchiveController* controller = nullptr)
        : QStyledItemDelegate(parent), controller_(controller) {}

    QSize sizeHint(const QStyleOptionViewItem&, const QModelIndex&) const override {
        return {300, controller_ ? TaskRowHeight : QueueRowHeight};
    }
    void paint(QPainter* painter, const QStyleOptionViewItem& option, const QModelIndex& index) const override {
        painter->save();
        painter->setRenderHint(QPainter::Antialiasing);
        painter->fillRect(option.rect, option.state & QStyle::State_Selected ? theme::RaisedColor(option.widget) : theme::SurfaceColor(option.widget));
        const auto ink = index.data(Ink).value<QColor>();
        const auto badgeText = index.data(Badge).toString();
        QRect title;
        if (controller_) {
            title = option.rect.adjusted(13, 0, -97, 0);
            if (index.data(RunningTask).toBool() && index.row() < controller_->taskCount()) {
                paintProgress(*painter, option.rect, title, controller_->taskAt(index.row()));
            } else {
                const auto result = index.data(Detail).toString();
                if (!result.isEmpty()) {
                    painter->setFont(desktop::type::Detail());
                    painter->setPen(ink == QColor(theme::Success) ? QColor(theme::Text) : ink);
                    const int width = std::min(360, title.width() * 45 / 100);
                    const auto text = painter->fontMetrics().elidedText(result, Qt::ElideRight, width);
                    painter->drawText(title, Qt::AlignRight | Qt::AlignVCenter | Qt::TextSingleLine, text);
                    title.setRight(title.right() - painter->fontMetrics().horizontalAdvance(text) - 12);
                }
            }
            const QRectF badge(option.rect.right() - 85, option.rect.center().y() - 11, 74, 23);
            auto tint = ink;
            tint.setAlpha(ink == QColor(theme::Error) ? 42 : 22);
            painter->setPen(Qt::NoPen);
            painter->setBrush(tint);
            painter->drawRoundedRect(badge, 6, 6);
            painter->setFont(desktop::type::Font(11.5, QFont::DemiBold));
            painter->setPen(ink);
            painter->drawText(badge, Qt::AlignCenter, badgeText);
        } else {
            title = option.rect.adjusted(65, 9, -17, -34);
            const QRectF badge(option.rect.left() + 15, option.rect.top() + 15, 36, 36);
            painter->setPen(Qt::NoPen); painter->setBrush(theme::RaisedColor(option.widget)); painter->drawRoundedRect(badge, 7, 7);
            painter->setFont(desktop::type::Font(10.5));
            painter->setPen(QColor(theme::Text)); painter->drawText(badge, Qt::AlignCenter, badgeText);
            painter->setFont(desktop::type::Detail());
            painter->setPen(ink);
            painter->drawText(title.translated(0, 24), Qt::AlignLeft | Qt::AlignVCenter,
                painter->fontMetrics().elidedText(index.data(Detail).toString(), Qt::ElideRight, title.width()));
        }
        painter->setFont(desktop::type::RowTitle()); painter->setPen(QColor(theme::Text));
        painter->drawText(title, Qt::AlignLeft | Qt::AlignVCenter, painter->fontMetrics().elidedText(index.data().toString(), Qt::ElideMiddle, title.width()));
        if (index.row() + 1 < index.model()->rowCount()) {
            painter->setPen(theme::DividerColor(option.widget));
            painter->drawLine(option.rect.bottomLeft() + QPoint(15, 0), option.rect.bottomRight() - QPoint(15, 0));
        }
        if ((option.state & QStyle::State_HasFocus) && (option.state & QStyle::State_KeyboardFocusChange)) {
            painter->setPen(QPen(theme::AccentColor(option.widget), 1)); painter->setBrush(Qt::NoBrush);
            painter->drawRoundedRect(QRectF(option.rect).adjusted(1, 1, -1, -1), 5, 5);
        }
        painter->restore();
    }
private:
    void paintProgress(QPainter& painter, const QRect& row, QRect& title, const ArchiveTask& task) const {
        const auto total = task.meter ? task.meter->total.load() : controller_->total();
        if (!total) return;
        const auto done = task.meter ? task.meter->done.load() : controller_->completed();
        const double fraction = std::min(1.0, double(done) / total);
        const double speed = controller_->paused() ? 0 : task.meter ? task.meter->speed : controller_->speed();
        const double megabytes = speed / (1024 * 1024);
        auto fill = controller_->paused() ? QColor(theme::Amber) : MagpieAccent();
        // A logarithmic scale keeps changes visible across both slow and fast volumes.
        fill.setAlphaF(0.12 + 0.25 * std::min(1.0, std::log2(1.0 + megabytes) / 10));
        painter.fillRect(QRect(row.topLeft(), QSize(qRound(row.width() * fraction), row.height())), fill);
        const auto rate = Q(FormatBytes(static_cast<uint64_t>(speed))) + QStringLiteral("/s");
        painter.setPen(QColor(theme::Text));
        painter.setFont(desktop::type::Detail());
        const auto metrics = title.right();
        painter.drawText(QRect(metrics - 43, row.top(), 44, row.height()), Qt::AlignRight | Qt::AlignVCenter,
                         QString::number(qRound(fraction * 100)) + '%');
        painter.drawText(QRect(metrics - 143, row.top(), 92, row.height()), Qt::AlignRight | Qt::AlignVCenter, rate);
        title.setRight(metrics - 150);
    }

    const ArchiveController* controller_;
};
class RoundedArchiveList final : public QListWidget {
protected:
    void resizeEvent(QResizeEvent* event) override {
        QListWidget::resizeEvent(event);
        QPainterPath outline;
        outline.addRoundedRect(QRectF(rect()), 12, 12);
        setMask(QRegion(outline.toFillPolygon().toPolygon()));
    }
};
void AddItem(QListWidget* list, const QString& name, const QString& detail, const QString& badge, QColor ink, const QString& path) {
    auto* item = new QListWidgetItem(name, list);
    item->setData(Detail, detail); item->setData(Badge, badge); item->setData(Ink, ink); item->setData(Path, path);
    item->setData(Qt::AccessibleDescriptionRole, detail);
    item->setToolTip(name + '\n' + detail + (path.isEmpty() ? QString{} : '\n' + path));
}

struct TaskLabel {
    QString text;
    QColor color;
};

TaskLabel ResultLabel(const ArchiveTask& task) {
    using Stage = ArchiveTask::Stage;
    switch (task.stage) {
    case Stage::Waiting: return {QStringLiteral("等待中"), QColor(theme::Muted)};
    case Stage::Running: return {task.action + QStringLiteral("中"), MagpieAccent()};
    case Stage::Extracted: return {QStringLiteral("已解压"), QColor(theme::Success)};
    case Stage::Associated: return {QStringLiteral("已关联"), QColor(theme::Muted)};
    case Stage::Cancelled: return {QStringLiteral("已取消"), QColor(theme::Amber)};
    case Stage::InnerFailed: return {QStringLiteral("内层失败"), QColor(theme::Amber)};
    case Stage::Finished:
        if (task.success) return {task.action + QStringLiteral("成功"), QColor(theme::Success)};
        return {task.action + QStringLiteral("失败"), QColor(theme::Error)};
    }
    return {};
}
}

class SpeedChart final : public QWidget {
public:
    explicit SpeedChart(ArchiveController& controller, QWidget* parent = nullptr) : QWidget(parent), controller_(controller) {
        setMinimumHeight(130); setObjectName(QStringLiteral("speedChart"));
        connect(&controller_, &ArchiveController::progressChanged, this, qOverload<>(&SpeedChart::update));
    }
protected:
    void paintEvent(QPaintEvent*) override {
        QPainter p(this); p.setRenderHint(QPainter::Antialiasing);
        const QRectF area = QRectF(rect()).adjusted(46, 10, -10, -22);
        double max = 1;
        for (double value : controller_.speedHistory()) max = std::max(max, value);
        p.setFont(desktop::type::Font(10.5));
        for (int line = 0; line < 4; ++line) {
            double y = area.bottom() - area.height() * line / 3;
            p.setPen(QPen(theme::BorderColor(this), 1, Qt::DotLine)); p.drawLine(QPointF(area.left(), y), QPointF(area.right(), y));
            p.setPen(QColor(theme::Muted));
            p.drawText(QRectF(0, y - 10, 40, 20), Qt::AlignRight | Qt::AlignVCenter,
                line == 0 ? QStringLiteral("0") : controller_.speedHistory().isEmpty() ? QString{} : QString::number(max * line / (3 * 1048576), 'f', 1));
        }
        p.setPen(Qt::NoPen); p.setBrush(theme::AccentColor(this));
        int index = 0;
        for (double value : controller_.speedHistory()) {
            double h = (area.height() - 3) * value / max;
            if (h > 0) p.drawRoundedRect(QRectF(area.left() + index * area.width() / 80, area.bottom() - h, std::max(2.0, area.width() / 80 - 2), h), 1, 1);
            ++index;
        }
        p.setPen(QColor(theme::Muted));
        p.drawText(QRectF(area.left(), area.bottom() + 4, area.width(), 18), Qt::AlignLeft | Qt::AlignVCenter, QStringLiteral("处理速度 · MB/s"));
    }
private:
    ArchiveController& controller_;
};

void ApplyArchiveTheme(QApplication& app) {
    app.setStyle(new DarkStyle(QStyleFactory::create(QStringLiteral("Fusion"))));
    auto palette = app.palette();
    palette.setColor(QPalette::Accent, MagpieAccent()); palette.setColor(QPalette::Link, MagpieAccent());
    app.setPalette(palette);
    app.setStyleSheet(app.styleSheet() + theme::WorkbenchStyleSheet(MagpieAccent()) + ShellStyle() + desktop::type::StyleSheet());
}
QIcon ArchiveIcon(bool menuBar) {
    QIcon icon;
    for (const int size : {16, 20, 24, 32, 40, 44, 48, 50, 64, 128, 150, 256, 1024}) {
        if (menuBar && size > 64) break;
        QPixmap image(size, size); image.fill(Qt::transparent);
        QPainter painter(&image); painter.setRenderHint(QPainter::Antialiasing);
        painter.scale(size / 64.0, size / 64.0);
        painter.setPen(Qt::NoPen);
        if (menuBar) {
            painter.translate(32, 32);
            painter.scale(1.23, 1.23);
            painter.translate(-32, -32);
        } else {
            QLinearGradient tile(32, 0, 32, 64);
            tile.setColorAt(0, QColor("#ffffff"));
            tile.setColorAt(1, QColor("#eceef5"));
            painter.setBrush(tile);
            painter.drawRoundedRect(QRectF(0, 0, 64, 64), 14, 14);
        }

        // The two ends of the folded N are related by a half turn.
        QPainterPath end;
        end.moveTo(10, 19);
        end.quadTo(10, 16, 14, 16);
        end.lineTo(24, 16);
        end.lineTo(24, 44.5);
        end.quadTo(24, 48.5, 20.5, 50.2);
        end.lineTo(13.5, 53.7);
        end.quadTo(10, 55.4, 10, 51.5);
        end.closeSubpath();
        QLinearGradient fold(10, 48, 24, 22);
        fold.setColorAt(0, QColor("#343754"));
        fold.setColorAt(1, QColor("#101127"));
        painter.setBrush(menuBar ? QBrush(Qt::black) : QBrush(fold));
        painter.drawPath(end);
        painter.save();
        painter.translate(64, 64);
        painter.rotate(180);
        painter.drawPath(end);
        painter.restore();

        QPainterPath ribbon;
        ribbon.moveTo(10, 19);
        ribbon.cubicTo(10, 16, 11.3, 14.5, 14, 13.2);
        ribbon.lineTo(20.2, 10.2);
        ribbon.quadTo(24.1, 8.3, 27, 12);
        ribbon.lineTo(50.5, 42.3);
        ribbon.quadTo(54, 46.8, 54, 45);
        ribbon.cubicTo(54, 48, 52.7, 49.5, 50, 50.8);
        ribbon.lineTo(43.8, 53.8);
        ribbon.quadTo(39.9, 55.7, 37, 52);
        ribbon.lineTo(13.5, 21.7);
        ribbon.quadTo(10, 17.2, 10, 19);
        QLinearGradient front(15, 12, 49, 52);
        front.setColorAt(0, QColor("#899bff"));
        front.setColorAt(0.5, QColor("#5c66ef"));
        front.setColorAt(1, QColor("#5442cd"));
        painter.setBrush(menuBar ? QBrush(Qt::black) : QBrush(front));
        painter.drawPath(ribbon);
        painter.end(); icon.addPixmap(image);
    }
    icon.setIsMask(menuBar);
    return icon;
}

ArchiveWindow::ArchiveWindow(ArchiveController& controller, bool compact) : controller_(controller), compact_(compact) {
    setObjectName(QStringLiteral("workbenchContent"));
    setProperty("workbenchAccent", MagpieAccent());
    setProperty("trayPalette", compact);
    if (compact) {
        auto sheet = theme::WorkbenchStyleSheet(MagpieAccent()) + ShellStyle() + desktop::type::StyleSheet();
        sheet.replace(theme::Canvas, "#1c1d21").replace(theme::Surface, "#25262c")
             .replace(theme::Raised, "#2e2f36").replace(theme::Border, "#323338")
             .replace(theme::Divider, "#323338").replace(theme::Muted, "#9c9ca6");
        setStyleSheet(sheet);
    }
    setWindowTitle(compact ? QStringLiteral("NestZip · 托盘") : QStringLiteral("NestZip"));
    setWindowIcon(ArchiveIcon()); setAcceptDrops(true);
    setFocusPolicy(Qt::StrongFocus);
    if (compact_) setWindowFlags(Qt::Tool | Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint);
    auto* layout = new QVBoxLayout(this); layout->setContentsMargins(0, 0, 0, 0); layout->setSpacing(0);
    QHBoxLayout* popupHeader = nullptr;
    if (compact_) {
        auto* header = popupHeader = new QHBoxLayout; header->setContentsMargins(10, 3, 10, 0); header->setSpacing(2);
        auto* brandGroup = new QWidget;
        auto* brandLayout = new QHBoxLayout(brandGroup); brandLayout->setContentsMargins(0, 0, 0, 0); brandLayout->setSpacing(9);
        auto* icon = new QLabel; icon->setPixmap(windowIcon().pixmap(20, 20)); brandLayout->addWidget(icon);
        auto* brand = Label(QStringLiteral("NestZip"), false, true); brand->setProperty("brand", true);
        brandLayout->addWidget(brand); header->addWidget(brandGroup); header->addStretch();
        auto* expand = new QToolButton; expand->setObjectName(QStringLiteral("expandWindow"));
        expand->setProperty("shellTool", true);
        expand->setIcon(desktop::HeaderLineIcon(desktop::HeaderIcon::External, true)); expand->setIconSize(QSize(15, 15));
        expand->setToolTip(QStringLiteral("打开主窗口"));
        expand->setAccessibleName(expand->toolTip()); expand->setFixedSize(30, 28); header->addWidget(expand);
        connect(expand, &QToolButton::clicked, this, [this] { emit expandRequested(page_); });
        layout->addLayout(header);
    }
    shell_ = new desktop::MagpieShell(compact_, this); layout->addWidget(shell_, 1);
    if (popupHeader) {
        popupHeader->insertWidget(2, shell_->updateBadge);
        popupHeader->insertWidget(popupHeader->count() - 1, shell_->refresh);
        popupHeader->addWidget(shell_->settings);
        auto* close = new QToolButton; close->setObjectName(QStringLiteral("closePopup"));
        close->setProperty("shellTool", true);
        close->setIcon(desktop::HeaderLineIcon(desktop::HeaderIcon::Close, true)); close->setIconSize(QSize(15, 15));
        close->setToolTip(QStringLiteral("关闭弹窗")); close->setAccessibleName(close->toolTip()); close->setFixedSize(30, 28);
        popupHeader->addWidget(close);
        connect(close, &QToolButton::clicked, this, &QWidget::hide);
    }
    shell_->navigate = [this](const QString& page) { navigate(page); };
    for (auto* page : {makeInputPage(false), makeInputPage(true), makeTasksPage(), makeSettingsPage(false), makeSettingsPage(true), makePasswordsPage()}) {
        auto* scroll = new QScrollArea; scroll->setWidgetResizable(true); scroll->setFrameShape(QFrame::NoFrame);
        scroll->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOn);
        auto* scrollbar = scroll->verticalScrollBar();
        scrollbar->setProperty("scrollable", false);
        connect(scrollbar, &QScrollBar::rangeChanged, scrollbar, [scrollbar](int minimum, int maximum) {
            const bool scrollable = maximum > minimum;
            if (scrollbar->property("scrollable").toBool() == scrollable) return;
            scrollbar->setProperty("scrollable", scrollable);
            scrollbar->style()->unpolish(scrollbar); scrollbar->style()->polish(scrollbar); scrollbar->update();
        });
        scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff); scroll->setWidget(page); shell_->pages->addWidget(scroll);
    }
    footer_ = new QHBoxLayout;
    footer_->setSpacing(8);
    status_ = Label(controller_.status(), true);
    status_->setObjectName(QStringLiteral("operationStatus"));
    status_->setWordWrap(true);
    status_->setContentsMargins(0, 6, 0, 10);
    footer_->addWidget(status_, 1);
    cancelScan_ = Button(QStringLiteral("取消扫描"), "cancelScan");
    footer_->addWidget(cancelScan_);
    layout->addLayout(footer_);
    connect(cancelScan_, &QPushButton::clicked, &controller_, &ArchiveController::cancel);
    connect(shell_->refresh, &QToolButton::clicked, &controller_, &ArchiveController::rescan);
    connect(shell_->panel, &QToolButton::clicked, this, &ArchiveWindow::quickPanelRequested);
    connect(shell_->updateBadge, &QToolButton::clicked, this, [this] {
        shell_->search->clear();
        navigate("about");
        const auto state = controller_.updates().state();
        if (state == UpdateManager::State::Ready && !controller_.busy()) installUpdate_->click();
        else if (state == UpdateManager::State::Available || state == UpdateManager::State::DownloadFailed)
            openUpdateNotes(NotesMode::Download);
        else if (state != UpdateManager::State::Downloading) openUpdateNotes(NotesMode::Preview);
    });
    connect(shell_->search, &QLineEdit::textChanged, this, &ArchiveWindow::filterSettings);
    connect(&controller_, &ArchiveController::queueChanged, this, &ArchiveWindow::refreshQueues);
    connect(&controller_, &ArchiveController::taskRowsChanged, this, [this](const QSet<int>& rows) {
        if (isVisible()) refreshTasks(rows);
        else tasksPending_ = true;
    });
    connect(&controller_, &ArchiveController::optionsChanged, this, &ArchiveWindow::syncOptions);
    connect(&controller_, &ArchiveController::busyChanged, this, &ArchiveWindow::syncBusy);
    connect(&controller_, &ArchiveController::busyChanged, this, &ArchiveWindow::showUpgradeOnce);
    connect(&controller_, &ArchiveController::progressChanged, this, [this] {
        if (isVisible() && page_ == "tasks") syncProgress();
    });
    connect(&controller_, &ArchiveController::passwordsChanged, this, &ArchiveWindow::refreshPasswords);
    connect(&controller_.updates(), &UpdateManager::changed, this, &ArchiveWindow::syncUpdates);
    connect(&controller_, &ArchiveController::statusChanged, this, &ArchiveWindow::syncStatus);
    auto* open = new QShortcut(QKeySequence::Open, this);
    connect(open, &QShortcut::activated, this, [this] { if (page_ == "extract" || page_ == "compress") pickFiles(); });
    auto* escape = new QShortcut(QKeySequence(Qt::Key_Escape), this);
    connect(escape, &QShortcut::activated, this, &QWidget::hide);
    refreshQueues(); refreshTasks(); refreshPasswords(); syncOptions(); syncBusy(); syncProgress(); syncUpdates(); navigate(QStringLiteral("extract"));
    setFocus(Qt::OtherFocusReason);
    if (compact_) { setMinimumWidth(440); resize(480, 700); }
    else {
        setMinimumSize(820, 620); resize(1100, 820);
        if (controller_.rememberGeometry) restoreGeometry(controller_.windowGeometry());
        connect(qApp, &QCoreApplication::aboutToQuit, this, [this] { controller_.saveWindowGeometry(saveGeometry()); });
    }
    alignPages();
}

QWidget* ArchiveWindow::makeInputPage(bool compress) {
    QVBoxLayout* layout;
    auto* page = Page(layout, compress ? "compressPage" : "extractPage");
    auto* start = compress ? Button(QStringLiteral("开始压缩"), "startCompression", true)
                           : Button(QStringLiteral("开始解压"), "startExtraction", true);
    const auto operation = compress ? ArchiveController::Operation::Compress : ArchiveController::Operation::Extract;
    connect(start, &QPushButton::clicked, this, [this, operation] { run(operation); });
    editable_ << start;

    auto* options = layout;
    if (compact_) {
        layout->setSpacing(8);
        layout->addWidget(start);
        if (!compress) layout->addWidget(makePasswordEntry(true));
        addQueue(layout, compress);
    } else {
        auto* content = new QWidget;
        content->setMaximumHeight(560);
        auto* columns = new QHBoxLayout(content);
        columns->setContentsMargins(0, 0, 0, 0);
        columns->setSpacing(16);
        auto* files = new QVBoxLayout;
        files->setSpacing(12);
        options = new QVBoxLayout;
        options->setSpacing(12);
        columns->addLayout(files, 12);
        columns->addLayout(options, 13);
        layout->addWidget(content, 1);
        layout->addStretch();
        addQueue(files, compress);
        if (!compress) options->addWidget(makePasswordEntry(true));
    }
    auto* card = compress ? makeCompressOptions() : makeExtractOptions();
    editable_ << card;
    options->addWidget(card, compact_ ? 0 : 1);
    if (!compact_) options->addWidget(start);
    return page;
}

void ArchiveWindow::addQueue(QVBoxLayout* layout, bool sources) {
    auto* toolbar = new QHBoxLayout;
    toolbar->setSpacing(8);
    auto* add = Button(QStringLiteral("添加文件…"), sources ? "addSource" : "addArchive");
    auto* folder = Button(QStringLiteral("添加文件夹…"), sources ? "addFolder" : "addExtractionFolder");
    auto* remove = Button(QStringLiteral("移除"), sources ? "removeSource" : "removeArchive");
    auto* clear = Button(QStringLiteral("清空"), sources ? "clearSources" : "clearArchives");
    toolbar->addWidget(add);
    toolbar->addWidget(folder);
    toolbar->addStretch();
    toolbar->addWidget(remove);
    toolbar->addWidget(clear);
    layout->addLayout(toolbar);
    editable_ << add << folder << remove << clear;
    connect(add, &QPushButton::clicked, this, [this] { pickFiles(); });
    connect(folder, &QPushButton::clicked, this, [this] { pickFiles(true); });
    connect(clear, &QPushButton::clicked, this, [this, sources] { controller_.clear(sources); });

    auto* card = new QFrame; card->setProperty("statModule", true);
    card->setObjectName(sources ? QStringLiteral("sourceDropZone") : QStringLiteral("archiveDropZone"));
    auto* body = new QVBoxLayout(card);
    body->setContentsMargins(1, 1, 1, 1);
    auto* pages = new QStackedWidget;
    if (compact_) {
        card->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Ignored);
        card->setMinimumHeight(QueueRowHeight + 4);
        card->setMaximumHeight(3 * QueueRowHeight + 4);
    }
    auto* empty = Button(QStringLiteral("添加文件或拖入此处"), sources ? "chooseSources" : "chooseArchives");
    empty->setProperty("dropTarget", true);
    empty->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    empty->setIcon(desktop::LineIcon(desktop::ShellIcon::File));
    pages->addWidget(empty);
    editable_.append(empty);
    connect(empty, &QPushButton::clicked, this, [this] { pickFiles(); });
    auto* list = new RoundedArchiveList;
    list->setFrameShape(QFrame::NoFrame);
    list->setObjectName(sources ? QStringLiteral("sourceList") : QStringLiteral("archiveList"));
    list->setItemDelegate(new ArchiveDelegate(list)); list->setUniformItemSizes(true);
    list->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff); list->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    pages->addWidget(list);
    body->addWidget(pages);
    layout->addWidget(card, 1);
    editable_ << list;
    connect(list, &QListWidget::currentRowChanged, this, &ArchiveWindow::syncQueueActions);
    connect(remove, &QPushButton::clicked, this, [this, list, sources] { controller_.remove(list->currentRow(), sources); });
    auto* shortcut = new QShortcut(QKeySequence(Qt::Key_Delete), list);
    shortcut->setContext(Qt::WidgetShortcut);
    connect(shortcut, &QShortcut::activated, remove, &QPushButton::click);

    if (sources) {
        sources_ = list;
        sourceQueue_ = pages;
        sourceCount_ = Label({}, true);
        layout->addWidget(sourceCount_);
        return;
    }
    archives_ = list;
    archiveQueue_ = pages;
    auto* actions = new QHBoxLayout;
    actions->setSpacing(8);
    auto* test = Button(QStringLiteral("检测完整性"), "testArchives");
    auto* correct = Button(QStringLiteral("修正名称"), "correctName");
    archiveCount_ = Label({}, true);
    archiveCount_->setWordWrap(true);
    actions->addWidget(archiveCount_, 1);
    actions->addWidget(test);
    actions->addWidget(correct);
    layout->addLayout(actions);
    editable_ << test << correct;
    connect(test, &QPushButton::clicked, this, [this] { run(ArchiveController::Operation::Test); });
    connect(correct, &QPushButton::clicked, this, [this] {
        controller_.start(ArchiveController::Operation::Correct, archives_->currentRow());
    });
}

QWidget* ArchiveWindow::makePasswordEntry(bool home) {
    auto* entry = new QWidget;
    auto* row = new QHBoxLayout(entry);
    row->setContentsMargins(0, 0, 0, 0);
    row->setSpacing(8);
    const auto hint = QStringLiteral("常用密码，回车保存");
    auto* input = Edit(home ? "quickPassword" : "passwordInput", hint);
    input->setMaxLength(8 * 1024 * 1024);
    input->setToolTip(QStringLiteral("可以一次粘贴多行，每行一个密码，回车保存到密码库"));
    auto* save = Button(QStringLiteral("粘贴并保存"), home ? "quickAddPassword" : "addPasswords", !home);
    save->ensurePolished();
    save->setMinimumWidth(save->sizeHint().width());
    row->addWidget(input, 1);
    row->addWidget(save);
    if (home) {
        auto* library = Button(QStringLiteral("密码库"), "openPasswordLists");
        row->addWidget(library);
        connect(library, &QPushButton::clicked, this, [this] { navigate(QStringLiteral("passwords")); });
    } else {
        auto* import = Button(QStringLiteral("导入文件…"), "importPasswords");
        import->setToolTip(QStringLiteral("每行一个密码，支持 UTF-8、UTF-16 和 GB18030"));
        row->addWidget(import);
        connect(import, &QPushButton::clicked, this, &ArchiveWindow::importPasswords);
    }
    editable_ << entry;
    auto* feedback = new QTimer(entry);
    feedback->setSingleShot(true);
    connect(feedback, &QTimer::timeout, input, [input, hint] { input->setPlaceholderText(hint); });
    const auto updateAction = [input, save, hint, feedback](const QString& text) {
        feedback->stop();
        input->setPlaceholderText(hint);
        save->setText(text.isEmpty() ? QStringLiteral("粘贴并保存") : QStringLiteral("保存密码"));
        save->setAccessibleName(save->text());
        save->setToolTip(text.isEmpty() ? QStringLiteral("将剪贴板中的密码直接存入密码库，每行一个") : QStringLiteral("保存到密码库（回车）"));
    };
    connect(input, &QLineEdit::textChanged, entry, updateAction);
    updateAction({});
    connect(save, &QPushButton::clicked, entry, [this, home, input, feedback] {
        if (controller_.busy()) return;
        const auto text = input->text().isEmpty() ? QApplication::clipboard()->text() : input->text();
        input->setFocus();
        if (text.isEmpty()) {
            input->setPlaceholderText(QStringLiteral("剪贴板中没有文本"));
            feedback->start(2200);
            return;
        }
        QString last;
        if (!controller_.addPasswords(text, home ? nullptr : &last)) return;
        input->clear();
        const auto suffix = home && !controller_.autoPasswords ? QStringLiteral(" · 自动尝试已关闭") : QString{};
        input->setPlaceholderText(controller_.status() + suffix);
        feedback->start(2500);
        if (!home) {
            const auto matches = passwordLists_->findItems(last, Qt::MatchExactly);
            if (!matches.isEmpty()) {
                if (matches.first()->isHidden()) shell_->search->clear();
                passwordLists_->setCurrentItem(matches.first());
                passwordLists_->scrollToItem(matches.first());
            }
        }
    });
    connect(input, &QLineEdit::returnPressed, entry, [input, save] {
        if (!input->text().isEmpty()) save->click();
    });
    return entry;
}

QWidget* ArchiveWindow::makeExtractOptions() {
    auto* card = Card(compact_);
    extractDestination_ = Edit("extractDestination", QStringLiteral("当前目录（源文件所在目录）"));
    auto* browse = Button(QStringLiteral("选择…"), "browseExtraction");
    Row(card, QStringLiteral("保存位置"), {}, WithBrowse(extractDestination_, browse));
    extractPassword_ = Edit("extractPassword", QStringLiteral("输入密码（可选）"));
    extractPassword_->setMaxLength(1024);
    saveCurrentPassword_ = Button(QStringLiteral("存入密码库"), "saveCurrentPassword");
    saveCurrentPassword_->ensurePolished();
    saveCurrentPassword_->setMinimumWidth(saveCurrentPassword_->sizeHint().width());
    saveCurrentPassword_->setToolTip(QStringLiteral("保存到密码库，继续优先用于本次解压"));
    Row(card, QStringLiteral("本次密码"), {}, WithBrowse(extractPassword_, saveCurrentPassword_));
    connect(saveCurrentPassword_, &QPushButton::clicked, this, [this] {
        if (!extractPassword_->text().isEmpty()) controller_.addPasswords(extractPassword_->text());
    });
    organizeMedia_ = Segments("organizeMedia", {QStringLiteral("关闭"), QStringLiteral("开启")});
    organizeMedia_->setToolTip(QStringLiteral("每组压缩包解压成功后，将视频和图片直接放在独立子文件夹中，再删除其他解压文件。无媒体、失败或取消时保留内容；原始压缩包和已有文件保留。"));
    Row(card, QStringLiteral("仅保留视频和图片"), QStringLiteral("开启后使用独立目录并解压内层，整理成功后删除其他解压文件"), organizeMedia_);
    extractMode_ = Segments("extractMode", {QStringLiteral("独立目录"), QStringLiteral("直接解压")});
    Row(card, QStringLiteral("解压方式"), {}, extractMode_);
    autoNested_ = Segments("autoNested", {QStringLiteral("关闭"), QStringLiteral("开启")});
    Row(card, QStringLiteral("自动解压内层"), {}, autoNested_, true);
    connect(browse, &QPushButton::clicked, this, [this] { pickDestination(false); });
    connect(extractDestination_, &QLineEdit::textEdited, this, [this](const QString& text) { controller_.extractDestination = text; controller_.notifyOptions(); });
    connect(extractPassword_, &QLineEdit::textEdited, this, [this](const QString& text) { controller_.extractPassword = text; controller_.notifyOptions(); });
    connect(extractMode_, &QTabBar::currentChanged, this, [this](int index) { if (synchronizing_) return; controller_.subfolder = index == 0; controller_.notifyOptions(); });
    connect(autoNested_, &QTabBar::currentChanged, this, [this](int index) {
        if (synchronizing_) return;
        controller_.autoNested = index == 1; controller_.savePreferences(); controller_.notifyOptions();
    });
    connect(organizeMedia_, &QTabBar::currentChanged, this, [this](int index) {
        if (synchronizing_) return;
        controller_.organizeMedia = index == 1; controller_.savePreferences(); controller_.notifyOptions();
    });
    return card;
}

QWidget* ArchiveWindow::makeCompressOptions() {
    auto* card = Card(compact_);
    archiveName_ = Edit("archiveName", QStringLiteral("压缩包名称"));
    Row(card, QStringLiteral("压缩包名称"), {}, archiveName_);
    compressDestination_ = Edit("compressDestination", QStringLiteral("源文件所在目录"));
    auto* browse = Button(QStringLiteral("选择…"), "browseCompression");
    Row(card, QStringLiteral("保存位置"), {}, WithBrowse(compressDestination_, browse));
    format_ = Segments("archiveFormat", {QStringLiteral("7z"), QStringLiteral("ZIP")});
    Row(card, QStringLiteral("压缩格式"), {}, format_);
    level_ = Segments("compressionLevel", {QStringLiteral("快速"), QStringLiteral("标准"), QStringLiteral("极限")});
    Row(card, QStringLiteral("压缩级别"), {}, level_);
    volume_ = new ComboBox; volume_->setObjectName(QStringLiteral("volumeSize")); volume_->setAccessibleName(QStringLiteral("分卷大小"));
    volume_->setEditable(true); volume_->addItems({QStringLiteral("不分卷"), "100M", "1G", "4G"}); volume_->setMinimumWidth(150);
    volume_->lineEdit()->setPlaceholderText(volume_->itemText(0));
    Row(card, QStringLiteral("分卷大小"), {}, volume_);
    volume_->setToolTip(QStringLiteral("例如 100M、1G；纯数字按 MB"));
    compressPassword_ = Edit("compressPassword", QStringLiteral("不加密"), true);
    Row(card, QStringLiteral("加密密码"), {}, compressPassword_, true);
    connect(browse, &QPushButton::clicked, this, [this] { pickDestination(true); });
    connect(archiveName_, &QLineEdit::textEdited, this, [this](const QString& text) { controller_.archiveName = text; controller_.notifyOptions(); });
    connect(compressDestination_, &QLineEdit::textEdited, this, [this](const QString& text) { controller_.compressDestination = text; controller_.notifyOptions(); });
    connect(compressPassword_, &QLineEdit::textEdited, this, [this](const QString& text) { controller_.compressPassword = text; controller_.notifyOptions(); });
    connect(volume_, &QComboBox::currentTextChanged, this, [this](const QString& text) { controller_.volumeSize = text; controller_.notifyOptions(); });
    connect(format_, &QTabBar::currentChanged, this, [this](int index) { if (synchronizing_) return; controller_.compression.format = index ? L"zip" : L"7z"; controller_.notifyOptions(); });
    connect(level_, &QTabBar::currentChanged, this, [this](int index) { if (synchronizing_) return; controller_.compression.level = index == 0 ? 1 : index == 1 ? 5 : 9; controller_.notifyOptions(); });
    return card;
}

QWidget* ArchiveWindow::makeTasksPage() {
    QVBoxLayout* layout; auto* page = Page(layout, "tasksPage");
    if (compact_) layout->setSpacing(8);
    pause_ = Button(QStringLiteral("暂停"), "pauseTask");
    cancel_ = Button(QStringLiteral("取消"), "cancelTask");
    if (!compact_) {
        auto* progressCard = Card();
        auto* body = static_cast<QVBoxLayout*>(progressCard->layout());
        body->setContentsMargins(12, 8, 12, 10);
        body->setSpacing(10);
        auto* header = new QHBoxLayout;
        taskState_ = Label(QStringLiteral("等待任务"), false, true);
        taskState_->setWordWrap(true);
        header->addWidget(taskState_, 1);
        header->addWidget(pause_);
        header->addWidget(cancel_);
        body->addLayout(header);
        progress_ = new QProgressBar;
        progress_->setObjectName(QStringLiteral("taskProgress"));
        progress_->setTextVisible(false);
        progress_->setFixedHeight(6);
        body->addWidget(progress_);

        auto* metrics = new QHBoxLayout;
        metrics->setSpacing(8);
        auto metric = [&](const QString& title, QLabel*& value) {
            auto* column = new QVBoxLayout;
            column->setSpacing(3);
            column->addWidget(Label(title, true));
            value = Label({}, false, true);
            value->setProperty("statValue", true);
            value->setAccessibleName(title);
            column->addWidget(value);
            metrics->addLayout(column, 1);
        };
        metric(QStringLiteral("任务"), jobs_);
        metric(QStringLiteral("已处理"), processed_);
        metric(QStringLiteral("速度"), speed_);
        metric(QStringLiteral("进度"), percent_);
        chart_ = new SpeedChart(controller_);
        body->addLayout(metrics);
        body->addWidget(chart_);
        layout->addWidget(progressCard);
    }

    auto* toolbar = new QHBoxLayout;
    taskFilter_ = Segments("taskFilter", {QStringLiteral("全部"), QStringLiteral("成功"), QStringLiteral("失败")});
    taskFilter_->setAccessibleName(QStringLiteral("按任务结果筛选"));
    toolbar->addWidget(taskFilter_);
    toolbar->addStretch();
    if (compact_) {
        toolbar->setSpacing(6);
        toolbar->addWidget(pause_);
        toolbar->addWidget(cancel_);
    }
    auto* open = Button(compact_ ? QStringLiteral("打开目录") : QStringLiteral("打开输出文件夹"), "openOutput");
    toolbar->addWidget(open);
    layout->addLayout(toolbar);
    connect(taskFilter_, &QTabBar::currentChanged, this, [this] { refreshTasks(); });
    connect(open, &QPushButton::clicked, this, &ArchiveWindow::openOutput);
    auto* card = new QFrame; card->setProperty("statModule", true);
    auto* rows = new QVBoxLayout(card); rows->setContentsMargins(1, 1, 1, 1);
    card->setMinimumHeight(QueueRowHeight + 4);
    card->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Ignored);
    taskQueue_ = new QStackedWidget;
    taskQueue_->addWidget(Empty(QStringLiteral("暂无任务")));
    tasks_ = new RoundedArchiveList; tasks_->setObjectName(QStringLiteral("taskList")); tasks_->setItemDelegate(new ArchiveDelegate(tasks_, &controller_));
    tasks_->setFrameShape(QFrame::NoFrame);
    tasks_->setUniformItemSizes(true);
    tasks_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    tasks_->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    taskQueue_->addWidget(tasks_); rows->addWidget(taskQueue_); layout->addWidget(card, 1);
    taskQueue_->addWidget(Empty(QStringLiteral("暂无成功记录")));
    taskQueue_->addWidget(Empty(QStringLiteral("暂无失败记录")));
    connect(tasks_, &QListWidget::itemActivated, this, [this] { openOutput(); });
    connect(tasks_, &QListWidget::currentRowChanged, this, &ArchiveWindow::syncOutputAction);
    connect(pause_, &QPushButton::clicked, &controller_, &ArchiveController::togglePause);
    connect(cancel_, &QPushButton::clicked, &controller_, &ArchiveController::cancel);
    return page;
}

QWidget* ArchiveWindow::makePasswordsPage() {
    QVBoxLayout* layout; auto* page = Page(layout, "passwordsPage");
    layout->addWidget(makePasswordEntry(false));
    passwordSummary_ = Label({}, true); passwordSummary_->setObjectName(QStringLiteral("passwordSummary"));
    layout->addWidget(passwordSummary_);
    passwordError_ = Label({}); passwordError_->setWordWrap(true); passwordError_->setStyleSheet(QStringLiteral("color: #f08078;"));
    passwordError_->hide(); layout->addWidget(passwordError_);

    auto* listCard = new QFrame; listCard->setProperty("statModule", true);
    auto* listLayout = new QVBoxLayout(listCard); listLayout->setContentsMargins(1, 1, 1, 1);
    passwordQueue_ = new QStackedWidget; passwordQueue_->setMinimumHeight(compact_ ? 132 : 164);
    passwordQueue_->addWidget(Empty(QStringLiteral("暂无保存的密码")));
    passwordLists_ = new RoundedArchiveList; passwordLists_->setObjectName(QStringLiteral("passwordLists"));
    passwordLists_->setAccessibleName(QStringLiteral("密码列表，双击编辑，勾选启用"));
    passwordLists_->setFrameShape(QFrame::NoFrame); passwordLists_->setUniformItemSizes(true);
    passwordLists_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff); passwordLists_->setTextElideMode(Qt::ElideMiddle);
    passwordLists_->setSelectionMode(QAbstractItemView::ExtendedSelection);
    passwordLists_->setEditTriggers(QAbstractItemView::DoubleClicked | QAbstractItemView::EditKeyPressed);
    passwordQueue_->addWidget(passwordLists_); listLayout->addWidget(passwordQueue_); layout->addWidget(listCard);
    auto* noMatches = Empty(QStringLiteral("没有匹配的密码"));
    noMatches->setObjectName(QStringLiteral("passwordsNoResults")); passwordQueue_->addWidget(noMatches);
    auto* actions = new QHBoxLayout;
    editPassword_ = Button(QStringLiteral("编辑"), "editPasswords");
    removePassword_ = Button(QStringLiteral("删除"), "removePasswords");
    actions->addWidget(editPassword_); actions->addWidget(removePassword_); actions->addStretch();
    actions->addWidget(Label(QStringLiteral("双击编辑 · 勾选启用"), true)); layout->addLayout(actions);

    auto* options = Card();
    autoPasswords_ = Segments("autoPasswords", {QStringLiteral("关闭"), QStringLiteral("开启")});
    autoPasswords_->setAccessibleName(QStringLiteral("自动尝试密码"));
    Row(options, QStringLiteral("自动尝试密码"), {}, autoPasswords_, true);
    autoPasswords_->setToolTip(QStringLiteral("解压和检测时尝试列表中勾选的密码，本次密码优先"));
    layout->addWidget(options); layout->addStretch();
    editable_ << options << passwordLists_;
    connect(editPassword_, &QPushButton::clicked, this, [this] {
        if (!controller_.busy() && passwordLists_->currentItem()) passwordLists_->editItem(passwordLists_->currentItem());
    });
    connect(removePassword_, &QPushButton::clicked, this, &ArchiveWindow::removeSelectedPasswords);
    auto* remove = new QShortcut(QKeySequence(Qt::Key_Delete), passwordLists_); remove->setContext(Qt::WidgetShortcut);
    connect(remove, &QShortcut::activated, this, &ArchiveWindow::removeSelectedPasswords);
    connect(passwordLists_, &QListWidget::itemSelectionChanged, this, &ArchiveWindow::syncPasswordActions);
    connect(passwordLists_, &QListWidget::itemChanged, this, [this](QListWidgetItem* item) {
        const auto original = item->data(PasswordValue).toString(), replacement = item->text();
        const bool enabled = item->checkState() == Qt::Checked;
        // Close the inline editor before a controller notification rebuilds both windows' lists.
        QTimer::singleShot(0, this, [this, original, replacement, enabled] {
            const bool saved = original == replacement ? controller_.setPasswordEnabled(original, enabled)
                : controller_.editPassword(original, replacement);
            if (!saved) refreshPasswords();
        });
    });
    connect(autoPasswords_, &QTabBar::currentChanged, this, [this](int index) {
        if (synchronizing_) return;
        controller_.autoPasswords = index == 1; controller_.savePreferences(); controller_.notifyOptions();
    });
    return page;
}

void ArchiveWindow::syncCurrentPassword() {
    const auto current = extractPassword_->text();
    const bool saved = !current.isEmpty() && controller_.passwordLibrary().enabledPasswords().contains(current);
    saveCurrentPassword_->setEnabled(!current.isEmpty() && !saved);
    saveCurrentPassword_->setText(saved ? QStringLiteral("已保存") : QStringLiteral("存入密码库"));
    saveCurrentPassword_->setAccessibleName(saveCurrentPassword_->text());
}

void ArchiveWindow::syncPasswordActions() {
    const auto selected = passwordLists_->selectedItems();
    const bool idle = !controller_.busy();
    editPassword_->setEnabled(idle && selected.size() == 1 && !selected.first()->isHidden());
    removePassword_->setEnabled(idle && std::any_of(selected.begin(), selected.end(), [](const auto* item) { return !item->isHidden(); }));
}

void ArchiveWindow::refreshPasswords() {
    syncCurrentPassword();
    const auto selectedValue = passwordLists_->currentItem() ? passwordLists_->currentItem()->text() : QString{};
    const int previousRow = passwordLists_->currentRow();
    const QSignalBlocker blocker(passwordLists_); passwordLists_->clear();
    int selected = -1;
    const auto& library = controller_.passwordLibrary();
    for (const auto& entry : library.uniquePasswords()) {
        auto* item = new QListWidgetItem(entry.value, passwordLists_);
        item->setFlags(item->flags() | Qt::ItemIsEditable | Qt::ItemIsUserCheckable);
        item->setCheckState(entry.enabled ? Qt::Checked : Qt::Unchecked);
        item->setSizeHint(QSize(200, PasswordRowHeight));
        item->setData(PasswordValue, entry.value); item->setData(SearchText, entry.value);
        item->setToolTip(QStringLiteral("<pre>%1</pre>").arg(entry.value.toHtmlEscaped()));
        item->setData(Qt::AccessibleDescriptionRole, entry.enabled ? QStringLiteral("已启用") : QStringLiteral("已停用"));
        if (entry.value == selectedValue) selected = passwordLists_->count() - 1;
    }
    if (selected < 0 && passwordLists_->count()) selected = std::clamp(previousRow, 0, passwordLists_->count() - 1);
    passwordLists_->setCurrentRow(selected);
    passwordQueue_->setCurrentIndex(passwordLists_->count() ? 1 : 0);
    const int height = passwordLists_->count() ? std::max(compact_ ? 132 : 164, std::min(passwordLists_->count(), compact_ ? 6 : 10) * PasswordRowHeight) : compact_ ? 132 : 164;
    passwordQueue_->setFixedHeight(height); passwordQueue_->parentWidget()->setFixedHeight(height + 2);
    passwordSummary_->setText(QStringLiteral("共 %1 个密码 · 已启用 %2 个").arg(library.uniquePasswords().size()).arg(library.enabledPasswords().size()));
    passwordError_->setText(controller_.passwordLibraryError()); passwordError_->setVisible(!controller_.passwordLibraryError().isEmpty());
    if (page_ == "passwords") filterSettings();
    syncPasswordActions();
}

void ArchiveWindow::removeSelectedPasswords() {
    if (controller_.busy()) return;
    QStringList values;
    for (const auto* item : passwordLists_->selectedItems()) if (!item->isHidden()) values.append(item->data(PasswordValue).toString());
    controller_.removePasswords(values);
}

void ArchiveWindow::importPasswords() {
    if (controller_.busy()) return;
    QScopedValueRollback<bool> modal(dialogOpen_, true);
    const auto files = QFileDialog::getOpenFileNames(this, QStringLiteral("导入密码"), {}, QStringLiteral("密码文本 (*.txt *.lst *.list *.dic);;所有文件 (*)"));
    if (files.isEmpty()) return;
    int imported = 0; QString lastError;
    for (const auto& file : files) {
        if (controller_.importPasswords(file)) ++imported;
        else lastError = controller_.status();
    }
    controller_.setStatus(lastError.isEmpty() ? QStringLiteral("已导入 %1 个密码文件，重复密码已合并").arg(imported)
        : QStringLiteral("已导入 %1 个文件，%2 个失败：%3").arg(imported).arg(files.size() - imported).arg(lastError));
    if (compact_) { raise(); activateWindow(); }
}

QWidget* ArchiveWindow::makeSettingsPage(bool about) {
    QVBoxLayout* layout; auto* page = Page(layout, about ? "aboutPage" : "settingsPage");
    auto* card = Card();
    if (about) {
        Row(card, QStringLiteral("NestZip"), {}, Label('v' + controller_.updates().currentVersion(), true));
        Row(card, QStringLiteral("压缩引擎"), {}, Label(QStringLiteral("7-Zip"), true));
        Row(card, QStringLiteral("压缩格式"), {}, Label(QStringLiteral("7z / ZIP"), true), true);
    } else {
        Row(card, QStringLiteral("外观"), {}, Label(QStringLiteral("深色"), true));
        hideOnBlur_ = Segments("hideOnBlur", {QStringLiteral("关闭"), QStringLiteral("开启")});
        hideOnBlur_->setAccessibleName(QStringLiteral("托盘弹窗自动收起"));
        Row(card, QStringLiteral("点击外部收起托盘弹窗"), {}, hideOnBlur_);
        rememberGeometry_ = Segments("rememberGeometry", {QStringLiteral("关闭"), QStringLiteral("开启")});
        rememberGeometry_->setAccessibleName(QStringLiteral("记住窗口尺寸"));
        Row(card, QStringLiteral("记住窗口大小和位置"), {}, rememberGeometry_);
        auto* passwords = Button(QStringLiteral("管理…"), "managePasswordLists");
        Row(card, QStringLiteral("密码列表"), {}, passwords, true);
#ifdef Q_OS_MACOS
        passwords->setToolTip(QStringLiteral("密码库由 macOS 钥匙串保护"));
#else
        passwords->setToolTip(QStringLiteral("密码库由当前 Windows 账户保护"));
#endif
        connect(passwords, &QPushButton::clicked, this, [this] { navigate(QStringLiteral("passwords")); });
        connect(hideOnBlur_, &QTabBar::currentChanged, this, [this](int index) { if (synchronizing_) return; controller_.hideOnBlur = index == 1; controller_.savePreferences(); controller_.notifyOptions(); });
        connect(rememberGeometry_, &QTabBar::currentChanged, this, [this](int index) { if (synchronizing_) return; controller_.rememberGeometry = index == 1; controller_.savePreferences(); controller_.notifyOptions(); });
    }
    layout->addWidget(card);
    if (about) {
        auto* updates = Card();
        auto* actions = new QWidget;
        auto* buttons = new QHBoxLayout(actions); buttons->setContentsMargins(0, 0, 0, 0); buttons->setSpacing(8);
        checkUpdate_ = Button(QStringLiteral("检查更新"), "checkUpdate"); downloadUpdate_ = Button(QStringLiteral("下载更新"), "downloadUpdate");
        installUpdate_ = Button(QStringLiteral("安装并重启"), "installUpdate", true); cancelUpdate_ = Button(QStringLiteral("取消"), "cancelUpdate");
        buttons->addWidget(checkUpdate_); buttons->addWidget(downloadUpdate_); buttons->addWidget(installUpdate_); buttons->addWidget(cancelUpdate_);
        auto* updateRow = Row(updates, QStringLiteral("在线更新"), controller_.updates().status(), actions);
        updateRow->setProperty("searchText", QStringLiteral("在线更新 检查更新 下载更新 安装并重启"));
        for (auto* label : updateRow->findChildren<QLabel*>()) if (label->property("settingDescription").toBool()) updateStatus_ = label;
        updateStatus_->setObjectName("updateStatus");
        auto& manager = controller_.updates();
        openNotes_ = Button(QStringLiteral("打开"), "showReleaseNotes");
        Row(updates, QStringLiteral("更新内容"), QStringLiteral("上次更新以来的改动和历史版本"), openNotes_);
        const auto pick = [this, updates](const char* name, const QString& title, const QStringList& texts,
                                          const QStringList& values, auto apply) {
            auto* combo = new ComboBox;
            combo->setObjectName(QString::fromLatin1(name));
            combo->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);
            for (int i = 0; i < texts.size(); ++i) combo->addItem(texts[i], values[i]);
            Row(updates, title, {}, combo);
            connect(combo, &QComboBox::currentIndexChanged, this, [this, combo, apply] {
                if (!synchronizing_) apply(controller_.updates(), combo->currentData().toString());
            });
            return combo;
        };
        notesWhen_ = pick("showNotesWhen", "何时显示更新内容", {"更新前", "更新后", "关闭"}, {"before", "after", "off"},
            [](UpdateManager& m, const QString& value) { m.setNotesWhen(value); });
        const auto toggle = [this, updates](const char* name, const QString& title, const QString& description, auto setter, bool last = false) {
            auto* bar = Segments(name, {QStringLiteral("关闭"), QStringLiteral("开启")});
            Row(updates, title, description, bar, last);
            connect(bar, &QTabBar::currentChanged, this, [this, setter](int index) {
                if (!synchronizing_) (controller_.updates().*setter)(index == 1);
            });
            return bar;
        };
        showBadge_ = toggle("showUpdateBadge", "顶栏更新按钮", "有新版时显示在主窗口和快捷面板", &UpdateManager::setShowBadge);
        autoUpdate_ = toggle("autoCheckUpdates", "自动检查更新", "启动后及指定间隔检查新版本", &UpdateManager::setAutoCheck);
        interval_ = pick("checkInterval", "检查间隔", {"30 分钟", "1 小时", "6 小时", "24 小时"}, {"30", "60", "360", "1440"},
            [](UpdateManager& m, const QString& value) { m.setIntervalMinutes(value.toInt()); });
        channel_ = pick("updateChannel", "更新渠道", {"每个版本", "每日版", "稳定版"}, {"every", "daily", "stable"},
            [](UpdateManager& m, const QString& value) { m.setChannel(value); });
        channel_->setToolTip(QStringLiteral("每日版每天选取一次。稳定版每周选取已发布至少三天的正式版本。"));
        autoDownload_ = toggle("autoDownloadUpdate", "自动下载更新", "后台每 24 小时最多下载一次",
                               &UpdateManager::setAutoDownload);
        auto silentHint = QStringLiteral("收起窗口且空闲时自动安装并重启，也可在退出时安装");
        if (!manager.supportsSilentInstall()) {
#ifdef Q_OS_MACOS
            silentHint = QStringLiteral("请将发行版拖到可写的应用程序目录");
#else
            silentHint = QStringLiteral("请使用当前用户安装版或可写目录中的便携版");
#endif
        }
        silentUpdate_ = toggle("silentUpdate", "静默更新", silentHint, &UpdateManager::setSilentInstall, true);
        layout->addWidget(updates);
        connect(checkUpdate_, &QPushButton::clicked, &manager, &UpdateManager::check);
        connect(cancelUpdate_, &QPushButton::clicked, &manager, &UpdateManager::cancel);
        connect(openNotes_, &QPushButton::clicked, this, [this] { openUpdateNotes(NotesMode::Preview); });
        connect(downloadUpdate_, &QPushButton::clicked, this, [this] {
            if (controller_.updates().notesWhen() == "before") openUpdateNotes(NotesMode::Download);
            else controller_.updates().download();
        });
        connect(installUpdate_, &QPushButton::clicked, this, [this] {
            if (controller_.updates().notesWhen() == "before") openUpdateNotes(NotesMode::Install);
            else if (QMessageBox::question(this, installUpdate_->text(),
                QStringLiteral("确认%1 v%2？").arg(installUpdate_->text(), controller_.updates().release().version),
                QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel) == QMessageBox::Yes)
                controller_.installUpdate();
        });
    }
    if (!about) {
        auto* actions = new QHBoxLayout; actions->addStretch(); auto* quit = Button(QStringLiteral("退出应用"), "quitApplication"); actions->addWidget(quit); layout->addLayout(actions);
        connect(quit, &QPushButton::clicked, &controller_, &ArchiveController::requestQuit);
    }
    auto* empty = Label(QStringLiteral("没有匹配的设置"), true);
    empty->setObjectName(QStringLiteral("settingsNoResults")); empty->hide(); layout->addWidget(empty);
    layout->addStretch(); return page;
}

void ArchiveWindow::navigate(const QString& requested) {
    const QString page = requested == "settings" ? QStringLiteral("general") : requested;
    const QStringList pages{"extract", "compress", "tasks", "general", "about", "passwords"};
    const int index = pages.indexOf(page); if (index < 0) return;
    if ((page_ == "passwords") != (page == "passwords")) shell_->search->clear();
    page_ = page; shell_->Select(page); shell_->pages->setCurrentIndex(index);
    shell_->search->setPlaceholderText(page == "passwords" ? QStringLiteral("查找密码") : QStringLiteral("查找设置"));
    shell_->search->setAccessibleName(shell_->search->placeholderText());
    syncStatus();
    if (page_ == "tasks") syncProgress();
    filterSettings();
}
QWidget* ArchiveWindow::pageWidget(int index) const { return shell_->pages->widget(index); }
void ArchiveWindow::pickFiles(bool folder) {
    if (controller_.busy()) return;
    QScopedValueRollback<bool> modal(dialogOpen_, true);
    QStringList paths;
    if (folder) {
        auto path = QFileDialog::getExistingDirectory(this, QStringLiteral("添加文件夹")); if (!path.isEmpty()) paths.append(path);
    } else paths = QFileDialog::getOpenFileNames(this, page_ == "compress" ? QStringLiteral("添加文件") : QStringLiteral("添加文件 · 自动识别并整理"), {}, QStringLiteral("所有文件 (*)"));
    if (paths.isEmpty()) return;
    controller_.queuePaths(paths, page_ == "compress");
    if (compact_) { raise(); activateWindow(); }
}
void ArchiveWindow::pickDestination(bool compression) {
    QScopedValueRollback<bool> modal(dialogOpen_, true);
    auto& destination = compression ? controller_.compressDestination : controller_.extractDestination;
    auto path = QFileDialog::getExistingDirectory(this, QStringLiteral("选择保存位置"), destination);
    if (!path.isEmpty()) { destination = QDir::toNativeSeparators(path); controller_.notifyOptions(); }
    if (compact_) { raise(); activateWindow(); }
}
void ArchiveWindow::refreshQueues() {
    const int archiveRow = archives_->currentRow(), sourceRow = sources_->currentRow();
    const QSignalBlocker archiveSignals(archives_), sourceSignals(sources_);
    archives_->clear();
    QSet<QString> associated;
    for (const auto& path : controller_.associatedInputFiles) associated.insert(path.toCaseFolded());
    for (const auto& plan : controller_.archives) {
        QString format = plan.format == L"rar5" ? QStringLiteral("rar") : Q(plan.format);
        QString detail; QColor ink = theme::MutedColor(this);
        if (!associated.isEmpty() && associated.contains(Q(plan.input).toCaseFolded())) { detail = QStringLiteral("已关联为内层 ZIP 分卷，随主包统一处理"); format = QStringLiteral("卷"); }
        else if (!plan.error.empty()) { detail = Q(plan.error); ink = QColor(theme::Error); }
        else {
            detail = Q(FormatBytes(plan.size)) + " · " + (plan.split ? QStringLiteral("%1 卷 · 已归组").arg(plan.volumes.size()) : QStringLiteral("已识别 %1").arg(format));
            if (plan.needsRename) { detail += QStringLiteral(" · 建议修正为 .%1").arg(format); ink = QColor(theme::Amber); }
            else detail += QStringLiteral(" · 待校验");
        }
        AddItem(archives_, QFileInfo(Q(plan.input)).fileName(), detail, format.isEmpty() ? QStringLiteral("?") : format, ink, Q(plan.input));
    }
    for (const auto& group : controller_.mediaInputs) {
        AddItem(archives_, group.name, QStringLiteral("%1 个媒体文件 · 复制、校验并分类").arg(group.files.size()), QStringLiteral("媒体"), theme::MutedColor(this), group.directory);
    }
    int kept = 0;
    while (kept < sources_->count() && kept < controller_.sources.size() &&
           sources_->item(kept)->data(Path).toString() == controller_.sources[kept]) ++kept;
    while (sources_->count() > kept) delete sources_->takeItem(sources_->count() - 1);
    for (auto i = kept; i < controller_.sources.size(); ++i) {
        const auto& path = controller_.sources[i];
        QFileInfo file(path);
        AddItem(sources_, file.fileName(), QDir::toNativeSeparators(file.absolutePath()), file.isDir() ? QStringLiteral("目录") : QStringLiteral("文件"), theme::MutedColor(this), path);
    }
    archives_->setCurrentRow(std::min(std::max(0, archiveRow), archives_->count() - 1));
    sources_->setCurrentRow(std::min(std::max(0, sourceRow), sources_->count() - 1));
    archiveQueue_->setCurrentIndex(archives_->count() ? 1 : 0); sourceQueue_->setCurrentIndex(sources_->count() ? 1 : 0);
    QStringList summary;
    if (!controller_.archives.empty()) summary << QStringLiteral("压缩包 %1 组").arg(controller_.archives.size());
    if (!controller_.mediaInputs.isEmpty()) summary << QStringLiteral("媒体 %1 组").arg(controller_.mediaInputs.size());
    if (!controller_.ignoredInputFiles.isEmpty()) summary << QStringLiteral("已忽略 %1 个辅助文件").arg(controller_.ignoredInputFiles.size());
    archiveCount_->setText(summary.join(QStringLiteral(" · ")));
    sourceCount_->setText(QStringLiteral("共 %1 个输入项目").arg(sources_->count()));
    sourceCount_->setVisible(sources_->count() > 0);
    syncQueueActions();
}
void ArchiveWindow::refreshTasks(const QSet<int>& rows) {
    const int count = controller_.taskCount();
    const int filter = taskFilter_->currentIndex();
    const QSignalBlocker block(tasks_);
    int selected = tasks_->currentRow();
    const bool follow = selected < 0 || selected == tasks_->count() - 1 || runningRows_.contains(selected);
    int waiting = -1;
    while (tasks_->count() > count) {
        runningRows_.remove(tasks_->count() - 1);
        delete tasks_->takeItem(tasks_->count() - 1);
    }
    const int oldCount = tasks_->count();
    auto update = [&](int row) {
        const auto& task = controller_.taskAt(row);
        auto* item = tasks_->item(row);
        if (!item) item = new QListWidgetItem(tasks_);
        const bool hidden = (filter == 1 && !task.succeeded()) || (filter == 2 && !task.failed());
        if (item->isHidden() != hidden) item->setHidden(hidden);
        if (rows.isEmpty() && !tasksPending_ && row < oldCount) return;
        const auto label = ResultLabel(task);
        const auto& detail = task.failureReason.isEmpty() ? task.detail : task.failureReason;
        QString result;
        if (task.succeeded() && !task.matchedPassword.isEmpty()) {
            result = QStringLiteral("密码  ") + task.matchedPassword;
        } else if (task.failed() || task.stage == ArchiveTask::Stage::InnerFailed) {
            result = detail.isEmpty() ? QStringLiteral("未知错误") : detail;
        }
        QString name = task.name;
        if (task.depth > 1 && !task.rootInput.isEmpty()) name.prepend(QFileInfo(task.rootInput).fileName() + QStringLiteral("  ›  "));
        item->setText(name);
        item->setData(Detail, result);
        item->setData(Badge, label.text);
        item->setData(Ink, label.color);
        item->setData(Path, task.output);
        item->setData(RunningTask, task.stage == ArchiveTask::Stage::Running);
        item->setData(Qt::AccessibleDescriptionRole, label.text + ' ' + detail);
        QStringList info{task.input.isEmpty() ? task.name : task.input, label.text, task.detail, task.output};
        if (task.succeeded() && !result.isEmpty()) info.insert(2, result);
        if (!task.failureReason.isEmpty() && !task.detail.contains(task.failureReason)) info.insert(2, task.failureReason);
        if (task.depth > 1) info.prepend(task.rootInput);
        info.removeAll(QString{});
        item->setToolTip(info.join('\n'));
        if (task.stage == ArchiveTask::Stage::Running) runningRows_.insert(row);
        else runningRows_.remove(row);
        if (waiting < 0 && task.stage == ArchiveTask::Stage::Waiting) waiting = row;
    };
    if (rows.isEmpty() || tasksPending_) {
        for (int row = 0; row < oldCount; ++row) update(row);
    } else {
        for (int row : rows) if (row < oldCount) update(row);
    }
    for (int row = oldCount; row < count; ++row) update(row);
    tasksPending_ = false;
    taskFilter_->setTabText(0, QStringLiteral("全部 %1").arg(count));
    taskFilter_->setTabText(1, QStringLiteral("成功 %1").arg(controller_.successes()));
    taskFilter_->setTabText(2, QStringLiteral("失败 %1").arg(controller_.failures()));
    const int visible = filter == 1 ? controller_.successes() : filter == 2 ? controller_.failures() : count;
    if (!visible) selected = -1;
    else if (follow || selected >= count || tasks_->item(selected)->isHidden()) {
        selected = count - 1;
        if (filter) {
            while (selected >= 0 && tasks_->item(selected)->isHidden()) --selected;
        } else if (!runningRows_.isEmpty()) selected = *std::min_element(runningRows_.begin(), runningRows_.end());
        else if (waiting >= 0) selected = waiting;
    }
    if (tasks_->currentRow() != selected) tasks_->setCurrentRow(selected);
    taskQueue_->setCurrentIndex(visible ? 1 : filter ? filter + 1 : 0);
    syncOutputAction();
}
void ArchiveWindow::syncOptions() {
    QScopedValueRollback<bool> syncing(synchronizing_, true);
    auto choice = [](QTabBar* tabs, bool checked) { tabs->setCurrentIndex(checked ? 1 : 0); };
    auto text = [](QLineEdit* edit, const QString& value) { if (edit->text() != value) { QSignalBlocker block(edit); edit->setText(value); } };
    text(extractDestination_, controller_.extractDestination); text(compressDestination_, controller_.compressDestination);
    text(extractPassword_, controller_.extractPassword); text(compressPassword_, controller_.compressPassword); text(archiveName_, controller_.archiveName);
    if (volume_->currentText() != controller_.volumeSize) {
        QSignalBlocker block(volume_);
        volume_->setCurrentText(controller_.volumeSize);
    }
    auto segment = [](desktop::SegmentedTabBar* tabs, int index) { if (tabs->currentIndex() != index) tabs->setCurrentIndex(index); };
    segment(format_, controller_.compression.format == L"zip" ? 1 : 0);
    segment(level_, controller_.compression.level == 1 ? 0 : controller_.compression.level == 9 ? 2 : 1);
    segment(extractMode_, controller_.subfolder || controller_.organizeMedia ? 0 : 1);
    extractMode_->setEnabled(!controller_.busy() && !controller_.organizeMedia);
    choice(hideOnBlur_, controller_.hideOnBlur);
    choice(rememberGeometry_, controller_.rememberGeometry);
    choice(autoPasswords_, controller_.autoPasswords);
    choice(autoNested_, controller_.autoNested || controller_.organizeMedia);
    autoNested_->setEnabled(!controller_.busy() && !controller_.organizeMedia);
    choice(organizeMedia_, controller_.organizeMedia);
    extractMode_->setToolTip(controller_.organizeMedia ? QStringLiteral("媒体整理使用独立目录") : QStringLiteral("已有文件不会覆盖"));
    autoNested_->setToolTip(controller_.organizeMedia ? QStringLiteral("媒体整理会解压所有内层压缩包")
        : QStringLiteral("逐层解压，成功后清理中间包；原始压缩包保留"));
    extractPassword_->setPlaceholderText(controller_.autoPasswords ? QStringLiteral("留空自动尝试密码库") : QStringLiteral("仅用于本次解压"));
    syncCurrentPassword();
    extractPassword_->setToolTip(controller_.autoPasswords ? QStringLiteral("手动输入的密码优先") : QString{});
    syncQueueActions();
}
void ArchiveWindow::syncBusy() {
    for (auto* control : editable_) control->setEnabled(!controller_.busy());
    extractMode_->setEnabled(!controller_.busy() && !controller_.organizeMedia);
    autoNested_->setEnabled(!controller_.busy() && !controller_.organizeMedia);
    syncQueueActions(); syncProgress();
    syncPasswordActions();
    syncUpdates();
    syncStatus();
    if (compact_) {
        pause_->setVisible(controller_.busy());
        cancel_->setVisible(controller_.busy());
        findChild<QPushButton*>("openOutput")->setVisible(!controller_.busy());
    }
    if (controller_.busy()) setDropActive(false);
}
void ArchiveWindow::syncQueueActions() {
    if (!archives_ || !sources_) return;
    const bool idle = !controller_.busy();
    auto enable = [this, idle](const char* name, bool available) {
        if (auto* button = findChild<QPushButton*>(QString::fromLatin1(name))) button->setEnabled(idle && available);
    };
    const int selected = archives_->currentRow();
    enable("removeArchive", selected >= 0);
    enable("removeSource", sources_->currentRow() >= 0);
    enable("clearArchives", archives_->count() || !controller_.ignoredInputFiles.isEmpty());
    enable("clearSources", sources_->count() > 0);
    enable("startExtraction", archives_->count() > 0);
    enable("testArchives", archives_->count() > 0);
    enable("startCompression", sources_->count() > 0);
    enable("correctName", selected >= 0 && static_cast<size_t>(selected) < controller_.archives.size()
        && controller_.archives[selected].needsRename);
    shell_->refresh->setEnabled(idle && archives_->count() > 0);
}
void ArchiveWindow::syncOutputAction() {
    auto* selected = tasks_->currentItem();
    findChild<QPushButton*>("openOutput")->setEnabled(selected && QFileInfo(selected->data(Path).toString()).isDir());
}
void ArchiveWindow::syncStatus() {
    status_->setText(controller_.status());
    const bool message = controller_.statusKind() == ArchiveController::StatusKind::Message && !controller_.status().isEmpty();
    status_->setVisible(message && (controller_.busy() || (page_ != "general" && page_ != "about")));
    cancelScan_->setVisible(controller_.scanningInputs() && page_ != "tasks");
    cancelScan_->setEnabled(!controller_.cancelling());
}
void ArchiveWindow::showUpgradeOnce() {
    if (compact_ || !isVisible() || controller_.busy() || QApplication::activeModalWidget()) return;
    if (controller_.updates().takeAutomaticNotes()) openUpdateNotes(NotesMode::Automatic);
}

void ArchiveWindow::openUpdateNotes(NotesMode mode) {
    if (QApplication::activeModalWidget()) return;
    auto& manager = controller_.updates();
    const bool automatic = mode == NotesMode::Automatic;
    const bool pending = !automatic && manager.pending();
    const auto target = pending ? "v" + manager.release().version : manager.currentTag();
    updates::NotesDialog::Options options;
    options.current = manager.currentTag();
    options.target = target;
    options.after = manager.previousTag();
    options.automatic = automatic;
    options.details = QStringLiteral("发行页");
    if (mode == NotesMode::Download) options.action = downloadUpdate_->text();
    if (mode == NotesMode::Install) options.action = installUpdate_->text();
    if (page_ == "extract") options.interests = {"extract", "archive", "解压"};
    if (page_ == "compress") options.interests = {"compress", "压缩"};
    auto* dialog = new updates::NotesDialog(options, this);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setWindowModality(Qt::ApplicationModal);
    connect(dialog, &updates::NotesDialog::quietToday, &manager, &UpdateManager::setQuietToday);
    connect(dialog, &updates::NotesDialog::detailsRequested, this, [this](const QString& tag) {
        QDesktopServices::openUrl(controller_.updates().feed().page(tag));
    });
    if (mode == NotesMode::Install || mode == NotesMode::Download) {
        const auto valid = [this, target, mode] {
            const auto& m = controller_.updates();
            if (target != "v" + m.release().version) return false;
            if (mode == NotesMode::Install) return m.state() == UpdateManager::State::Ready && !controller_.busy();
            return m.state() == UpdateManager::State::Available || m.state() == UpdateManager::State::DownloadFailed;
        };
        const auto refreshAction = [dialog, valid] {
            const bool enabled = valid();
            dialog->setActionEnabled(enabled, enabled ? QString{} : QStringLiteral("任务运行中或版本已变化，请稍后重试"));
        };
        refreshAction();
        connect(&controller_, &ArchiveController::busyChanged, dialog, refreshAction);
        connect(&manager, &UpdateManager::changed, dialog, refreshAction);
        connect(dialog, &QDialog::accepted, this, [this, valid, mode] {
            if (!valid()) return;
            if (mode == NotesMode::Install) controller_.installUpdate();
            else controller_.updates().download();
        });
    }
    updates::History fallback;
    const auto installed = manager.installedNotes();
    if (!pending && !installed.isEmpty() && installed.first().version == target) {
        dialog->setHistory(installed);
        if (automatic && updates::groupChanges(updates::selectRange(installed, options.after, target)).isEmpty()) {
            dialog->deleteLater();
            return;
        }
        dialog->show();
        return;
    }
    if (pending && !manager.release().notes.isEmpty())
        fallback.append(updates::parseMarkdown(target, manager.release().notes, {QStringLiteral("安装包说明")}));
    const auto load = [this, weak = QPointer<updates::NotesDialog>(dialog), target, automatic, fallback, installed](bool refresh) {
        auto& feed = controller_.updates().feed();
        weak->setHistory(fallback + feed.cached() + installed, QStringLiteral("正在读取更新内容…"));
        feed.notes(target, [this, weak, target, automatic, fallback, installed](updates::History items, QString error) {
            if (!weak) return;
            items += installed;
            if (!fallback.isEmpty() && (items.isEmpty() || items.first().version != target)) items.prepend(fallback.first());
            if (automatic && !weak->isVisible()) {
                const auto range = updates::selectRange(items, controller_.updates().previousTag(), target);
                if (!isVisible() || controller_.busy() || QApplication::activeModalWidget() ||
                    controller_.updates().notesWhen() == "off" || updates::groupChanges(range).isEmpty()) {
                    weak->deleteLater();
                    return;
                }
                weak->show();
            }
            const bool failed = !error.isEmpty();
            if (failed && !items.isEmpty()) error = QStringLiteral("暂时无法刷新，显示已有记录 · ") + error;
            weak->setHistory(items, error, failed);
        }, refresh);
    };
    connect(dialog, &updates::NotesDialog::retryRequested, dialog, [load] { load(true); });
    if (!automatic) dialog->show();
    load(false);
}

void ArchiveWindow::syncUpdates() {
    if (!updateStatus_) return;
    auto& update = controller_.updates();
    using State = UpdateManager::State;
    const bool pending = update.silentInstallPending();
    updateStatus_->setText(pending ? QStringLiteral("版本 %1 已校验，等待空闲或退出时安装").arg(update.release().version) : update.status());
    shell_->updateBadge->setVisible(update.pending() && update.showBadge());
    shell_->updateBadge->setText(update.state() == State::Ready ? QStringLiteral("更新就绪") :
                                 update.state() == State::Downloading ? QStringLiteral("下载中") : QStringLiteral("更新"));
    shell_->updateBadge->setToolTip(update.status());
    openNotes_->setEnabled(update.state() != State::Installing);
    checkUpdate_->setEnabled(!update.busy());
    const bool retry = update.state() == UpdateManager::State::DownloadFailed;
    checkUpdate_->setVisible(update.state() == UpdateManager::State::Idle || update.state() == UpdateManager::State::Error || retry);
#ifdef Q_OS_MACOS
    installUpdate_->setText(update.supportsSilentInstall() ? QStringLiteral("安装并重启") : QStringLiteral("打开磁盘映像"));
    installUpdate_->setAccessibleName(installUpdate_->text());
    if (!update.canDownload()) downloadUpdate_->setText(QStringLiteral("打开发行页"));
    else downloadUpdate_->setText(retry ? QStringLiteral("重新下载") : QStringLiteral("下载更新"));
#else
    downloadUpdate_->setText(retry ? QStringLiteral("重新下载") : QStringLiteral("下载更新"));
#endif
    downloadUpdate_->setVisible(update.state() == UpdateManager::State::Available || retry);
    installUpdate_->setVisible(update.state() == UpdateManager::State::Ready);
    installUpdate_->setEnabled(!controller_.busy());
    installUpdate_->setToolTip(controller_.busy() ? QStringLiteral("当前任务结束后可以安装更新") : installUpdate_->text());
    downloadUpdate_->setAccessibleName(downloadUpdate_->text());
    cancelUpdate_->setVisible(pending || update.state() == UpdateManager::State::Checking || update.state() == UpdateManager::State::Downloading);
    cancelUpdate_->setToolTip(pending ? QStringLiteral("取消此版本的静默更新") : QStringLiteral("取消"));
    const QScopedValueRollback<bool> syncing(synchronizing_, true);
    autoUpdate_->setCurrentIndex(update.autoCheck() ? 1 : 0);
    showBadge_->setCurrentIndex(update.showBadge() ? 1 : 0);
    autoDownload_->setCurrentIndex(update.autoDownload() ? 1 : 0);
    autoDownload_->setEnabled(update.autoCheck());
    silentUpdate_->setCurrentIndex(update.silentInstall() ? 1 : 0);
    silentUpdate_->setEnabled(update.supportsSilentInstall() && update.autoCheck() && update.autoDownload());
    interval_->setEnabled(update.autoCheck());
    channel_->setEnabled(!update.busy());
    interval_->setCurrentIndex(interval_->findData(QString::number(update.intervalMinutes())));
    channel_->setCurrentIndex(channel_->findData(update.channel()));
    notesWhen_->setCurrentIndex(notesWhen_->findData(update.notesWhen()));
    if (page_ == "about") filterSettings();
}
void ArchiveWindow::syncProgress() {
    if (tasks_->isVisible()) {
        for (int row : std::as_const(runningRows_)) tasks_->update(tasks_->model()->index(row, 0));
    }
    pause_->setText(controller_.paused() ? QStringLiteral("继续") : QStringLiteral("暂停"));
    pause_->setEnabled(controller_.busy() && !controller_.scanningInputs() && !controller_.cancelling()); cancel_->setEnabled(controller_.busy() && !controller_.cancelling());
    if (compact_) return;

    const auto [completed, total] = controller_.runningProgress();
    const double fraction = total ? std::min(1.0, static_cast<double>(completed) / total) : 0;
    jobs_->setText(controller_.jobCount() ? QStringLiteral("%1 / %2").arg(controller_.jobIndex()).arg(controller_.jobCount()) : QStringLiteral("—"));
    processed_->setText(Q(FormatBytes(completed))); speed_->setText(Q(FormatBytes(static_cast<uint64_t>(controller_.speed()))) + "/s");
    const bool indeterminate = controller_.busy() && !total;
    percent_->setText(total ? QString::number(fraction * 100, 'f', 0) + '%' : QStringLiteral("—"));
    progress_->setRange(0, indeterminate ? 0 : 1000);
    progress_->setValue(static_cast<int>(fraction * 1000));
    chart_->setVisible(controller_.jobCount() > 0 && !controller_.speedHistory().isEmpty());
    taskState_->setText(controller_.busy() ? controller_.paused() ? QStringLiteral("任务已暂停") : controller_.cancelling() ? QStringLiteral("正在取消…")
        : controller_.scanningInputs() ? QStringLiteral("正在扫描文件和目录")
        : controller_.matchingPassword() ? QStringLiteral("匹配密码 · %1 / %2").arg(controller_.passwordAttempt()).arg(controller_.passwordTotal())
        : controller_.cleaningIntermediates() ? QStringLiteral("正在清理中间包")
        : controller_.organizingMedia() ? QStringLiteral("正在整理视频和图片") : QStringLiteral("正在处理")
        : controller_.tasks.isEmpty() ? QStringLiteral("等待任务") : QStringLiteral("任务结束"));
    if (controller_.busy() && controller_.extractionDepth() && !controller_.cleaningIntermediates() && !controller_.organizingMedia()) taskState_->setText(taskState_->text() + QStringLiteral(" · 第 %1 层").arg(controller_.extractionDepth()));
}
void ArchiveWindow::filterSettings() {
    if (page_ == "passwords") {
        const auto query = shell_->search->text().trimmed();
        int firstVisible = -1;
        for (int i = 0; i < passwordLists_->count(); ++i) {
            const bool matches = passwordLists_->item(i)->data(SearchText).toString().contains(query, Qt::CaseInsensitive);
            passwordLists_->item(i)->setHidden(!matches);
            if (matches && firstVisible < 0) firstVisible = i;
        }
        if (!passwordLists_->currentItem() || passwordLists_->currentItem()->isHidden()) passwordLists_->setCurrentRow(firstVisible);
        passwordQueue_->setCurrentIndex(firstVisible >= 0 ? 1 : query.isEmpty() ? 0 : 2);
        return;
    }
    if (page_ != "general" && page_ != "about") return;
    const auto query = shell_->search->text().trimmed();
    auto* page = shell_->pages->currentWidget();
    int matches = 0;
    for (auto* row : page->findChildren<QFrame*>()) {
        if (!row->property("settingsRow").toBool() && !row->property("searchableCard").toBool()) continue;
        const bool visible = query.isEmpty() || row->property("searchText").toString().contains(query, Qt::CaseInsensitive);
        row->setVisible(visible); if (visible) ++matches;
    }
    for (auto* card : page->findChildren<QFrame*>()) {
        if (!card->property("settingsCard").toBool()) continue;
        QList<QFrame*> visibleRows;
        for (auto* row : card->findChildren<QFrame*>(QString{}, Qt::FindDirectChildrenOnly))
            if (row->property("settingsRow").toBool() && !row->isHidden()) visibleRows.append(row);
        card->setVisible(!visibleRows.isEmpty());
        for (auto* row : visibleRows) {
            const bool last = row == visibleRows.last();
            if (row->property("settingsLastRow").toBool() == last) continue;
            row->setProperty("settingsLastRow", last); row->style()->unpolish(row); row->style()->polish(row);
        }
    }
    if (auto* empty = page->findChild<QLabel*>("settingsNoResults")) empty->setVisible(matches == 0);
}
void ArchiveWindow::run(ArchiveController::Operation operation) {
    if (controller_.start(operation)) navigate(QStringLiteral("tasks"));
}
void ArchiveWindow::openOutput() {
    auto* selected = tasks_->currentItem();
    const auto output = selected ? selected->data(Path).toString() : QString{};
    if (!QFileInfo(output).isDir()) {
        controller_.setStatus(QStringLiteral("请选择有输出目录的任务")); return;
    }
    QDesktopServices::openUrl(QUrl::fromLocalFile(output));
}
void ArchiveWindow::closeEvent(QCloseEvent* event) {
    if (!compact_) controller_.saveWindowGeometry(saveGeometry());
    if (compact_ || QSystemTrayIcon::isSystemTrayAvailable()) { event->ignore(); hide(); }
    else { event->ignore(); controller_.requestQuit(); }
}
void ArchiveWindow::dragEnterEvent(QDragEnterEvent* event) {
    if (!controller_.busy() && event->mimeData()->hasUrls()) {
        for (const auto& url : event->mimeData()->urls()) if (url.isLocalFile()) {
            setDropActive(true); event->acceptProposedAction(); return;
        }
    }
    event->ignore();
}
void ArchiveWindow::dragLeaveEvent(QDragLeaveEvent* event) {
    setDropActive(false); event->accept();
}
void ArchiveWindow::setDropActive(bool active) {
    for (const auto* name : {"archiveDropZone", "sourceDropZone"}) {
        auto* card = findChild<QFrame*>(QString::fromLatin1(name));
        const bool highlighted = active && ((page_ == "compress") == (card->objectName() == "sourceDropZone"));
        if (card->property("dropActive").toBool() == highlighted) continue;
        card->setProperty("dropActive", highlighted);
        card->style()->unpolish(card); card->style()->polish(card); card->update();
    }
}
void ArchiveWindow::dropEvent(QDropEvent* event) {
    setDropActive(false);
    if (controller_.busy()) { event->ignore(); return; }
    QStringList paths;
    for (const auto& url : event->mimeData()->urls()) if (url.isLocalFile()) paths.append(url.toLocalFile());
    if (paths.isEmpty()) { event->ignore(); return; }
    if (page_ != "compress") navigate(QStringLiteral("extract"));
    controller_.queuePaths(paths, page_ == "compress");
    event->acceptProposedAction();
}
bool ArchiveWindow::event(QEvent* event) {
    if (compact_ && event->type() == QEvent::WindowDeactivate && controller_.hideOnBlur && !dialogOpen_) {
        QTimer::singleShot(0, this, [this] {
            auto* childPopup = QApplication::activePopupWidget();
            if (childPopup && isAncestorOf(childPopup)) return;
            if (controller_.hideOnBlur && !dialogOpen_ && !isActiveWindow() && !QApplication::activeModalWidget()) { dismissedAt_ = QDateTime::currentMSecsSinceEpoch(); hide(); }
        });
    }
    return QWidget::event(event);
}
void ArchiveWindow::showEvent(QShowEvent* event) {
    QWidget::showEvent(event);
    if (!compact_) QTimer::singleShot(300, this, &ArchiveWindow::showUpgradeOnce);
    if (tasksPending_) refreshTasks();
    syncProgress();
    alignPages();
#ifdef Q_OS_WIN
    if (QGuiApplication::platformName() != "windows") return;
    BOOL dark = TRUE; DWORD corners = 2; COLORREF color = RGB(26, 26, 30);
    auto handle = reinterpret_cast<HWND>(winId());
    DwmSetWindowAttribute(handle, 20, &dark, sizeof(dark)); DwmSetWindowAttribute(handle, 33, &corners, sizeof(corners));
    DwmSetWindowAttribute(handle, 35, &color, sizeof(color));
#endif
}
void ArchiveWindow::resizeEvent(QResizeEvent* event) {
    QWidget::resizeEvent(event);
    alignPages();
}
void ArchiveWindow::alignPages() {
    if (!shell_) return;
    const int inset = desktop::metrics::ContentInset(width(), compact_);
    for (int index = 0; index < shell_->pages->count(); ++index) {
        auto* scroll = qobject_cast<QScrollArea*>(shell_->pages->widget(index));
        if (!scroll) continue;
        const int gutter = scroll->verticalScrollBar()->sizeHint().width();
        scroll->widget()->layout()->setContentsMargins(inset, 2, std::max(0, inset - gutter), compact_ ? 8 : 12);
    }
    if (footer_) footer_->setContentsMargins(inset, 0, inset, 0);
}
void ArchiveWindow::toggleAtTray(const QRect& trayGeometry) {
    if (isVisible()) { hide(); return; }
    if (QDateTime::currentMSecsSinceEpoch() - dismissedAt_ < 250) return;
    const QPoint anchor = trayGeometry.isValid() ? trayGeometry.center() : QCursor::pos();
    auto* screen = QGuiApplication::screenAt(anchor); if (!screen) screen = QGuiApplication::primaryScreen();
    const auto area = screen->availableGeometry().adjusted(8, 8, -8, -8);
    resize(std::min(480, area.width()), std::min(700, area.height()));
    move(std::clamp(anchor.x() - width() / 2, area.left(), std::max(area.left(), area.right() - width() + 1)),
        std::clamp(anchor.y() - height() - 8, area.top(), std::max(area.top(), area.bottom() - height() + 1)));
    show(); raise(); activateWindow();
}
