#include "window.h"

#include "canvas.h"
#include "colorpicker.h"
#include "filemodule.h"
#include "imageviewer.h"
#include "inspectorfield.h"
#include "openmv.h"
#include "scope.h"
#include "screencolorpicker.h"
#include "textdisplay.h"
#include "waveform.h"
#include "webapi.h"

#include <QAction>
#include <QActionGroup>
#include <QApplication>
#include <QCloseEvent>
#include <QComboBox>
#include <QColorDialog>
#include <QCoreApplication>
#include <QDockWidget>
#include <QDir>
#include <QDoubleSpinBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QFontDatabase>
#include <QFontMetrics>
#include <QFormLayout>
#include <QGraphicsScene>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QLocale>
#include <QMenuBar>
#include <QMessageBox>
#include <QPainter>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QPointer>
#include <QScrollArea>
#include <QScrollBar>
#include <QScreen>
#include <QSerialPortInfo>
#include <QSettings>
#include <QShortcut>
#include <QSignalBlocker>
#include <QStandardPaths>
#include <QStatusBar>
#include <QStyle>
#include <QStyleHints>
#include <QStyledItemDelegate>
#include <QToolBar>
#include <QToolButton>
#include <QToolTip>
#include <QThread>
#include <QTextCursor>
#include <QVBoxLayout>
#include <QtMath>
#include <algorithm>
#include <memory>
#ifdef Q_OS_WIN
#include "windowstitlebar.h"

#include <QScopeGuard>
#include <qt_windows.h>
#include <dwmapi.h>
#include <shobjidl.h>
#include <windowsx.h>
#endif

namespace {
QRect boundedWindowGeometry(const QRect &rect)
{
    if (!rect.isValid())
        return rect;
    for (const QScreen *screen : QGuiApplication::screens()) {
        if (screen->availableGeometry().intersects(rect))
            return rect;
    }
    const QScreen *primary = QGuiApplication::primaryScreen();
    if (!primary)
        return rect;
    QRect centered = rect;
    centered.moveCenter(primary->availableGeometry().center());
    return centered;
}

void showColor(QPushButton &button, const QColor &color)
{
    QPixmap swatch(16, 16);
    swatch.fill(color);
    button.setIcon(QIcon(swatch));
    button.setText(color.name().toUpper());
}

const QString projectFilter = "FantasyHost 工程 (*.fhgraph)";
const QString csvFilter = "CSV 文件 (*.csv)";
const QString lastProjectSetting = "project/lastFile";
const QString appearanceSetting = "view/appearance";
const QString windowGeometrySetting = "windowGeometry";
const QString windowFrameSetting = "windowFrame";
const QString windowFrameRatioSetting = "windowFrameRatio";
const QString windowMaximizedSetting = "windowMaximized";
const QString windowLayoutSetting = "windowLayout";
constexpr qsizetype serialPreviewLimit = 16 * 1024;
const QMap<QString, WorkspaceIcon> moduleIcons{
    {"control", WorkspaceIcon::Control}, {colorPickerType, WorkspaceIcon::Color},
    {"serial", WorkspaceIcon::Serial}, {openMvType, WorkspaceIcon::Camera}, {imageViewerType, WorkspaceIcon::Image},
    {"scope", WorkspaceIcon::Waveform},
    {"recorder", WorkspaceIcon::Recorder}, {formattedTextType, WorkspaceIcon::Template}, {textDisplayType, WorkspaceIcon::Text},
    {"spectrum", WorkspaceIcon::Spectrum},
    {"filter", WorkspaceIcon::Filter},
    {fileModuleType, WorkspaceIcon::File}, {webApiType, WorkspaceIcon::WebApi},
};

#ifdef Q_OS_WIN
// Older Windows SDK headers do not define this documented DWM attribute.
constexpr DWORD immersiveDarkModeAttribute = 20;
constexpr DWORD captionColorAttribute = 35;

std::optional<bool> windowsAppUsesDarkTheme()
{
    DWORD light = 0;
    DWORD size = sizeof(light);
    const auto status = RegGetValueW(HKEY_CURRENT_USER,
        LR"(Software\Microsoft\Windows\CurrentVersion\Themes\Personalize)", L"AppsUseLightTheme",
        RRF_RT_REG_DWORD, nullptr, &light, &size);
    if (status != ERROR_SUCCESS)
        return std::nullopt;
    return light == 0;
}

QRect windowFrameRect(HWND hwnd, bool normal)
{
    if (normal) {
        WINDOWPLACEMENT placement{};
        placement.length = sizeof(placement);
        if (GetWindowPlacement(hwnd, &placement)) {
            const RECT &rect = placement.rcNormalPosition;
            return QRect(rect.left, rect.top, rect.right - rect.left, rect.bottom - rect.top);
        }
    }
    RECT rect{};
    if (GetWindowRect(hwnd, &rect))
        return QRect(rect.left, rect.top, rect.right - rect.left, rect.bottom - rect.top);
    return {};
}

class WindowHeader final : public QWidget {
public:
    using QWidget::QWidget;

    void setCaptionBounds(const QRect &bounds)
    {
        if (captionBounds != bounds) {
            captionBounds = bounds;
            update();
        }
    }

protected:
    void paintEvent(QPaintEvent *) override
    {
        if (!captionBounds.isEmpty()) {
            // Leave the DWM caption buttons visible through the Qt backing store.
            QPainter painter(this);
            painter.setCompositionMode(QPainter::CompositionMode_Source);
            painter.fillRect(captionBounds, Qt::transparent);
        }
    }

private:
    QRect captionBounds;
};

struct ReleaseComObject {
    void operator()(IUnknown *object) const { object->Release(); }
};

QString chooseWindowsExportFile(QWidget *parent, const QString &directory, const QString &caption, bool image, QString &error)
{
    const auto check = [&error](HRESULT result) {
        if (SUCCEEDED(result))
            return true;
        if (result != HRESULT_FROM_WIN32(ERROR_CANCELLED))
            error = QString("Windows 保存对话框出错（0x%1）。").arg(quint32(result), 8, 16, QLatin1Char('0'));
        return false;
    };
    if (!check(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED)))
        return {};
    const auto uninitialize = qScopeGuard([] { CoUninitialize(); });

    IFileSaveDialog *nativeDialog = nullptr;
    if (!check(CoCreateInstance(CLSID_FileSaveDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&nativeDialog))))
        return {};
    const std::unique_ptr<IFileSaveDialog, ReleaseComObject> dialog(nativeDialog);
    // The atomic writer checks access when it creates the actual export.
    constexpr DWORD options = FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST | FOS_OVERWRITEPROMPT | FOS_NOCHANGEDIR | FOS_NOTESTFILECREATE;
    const COMDLG_FILTERSPEC filter = image ? COMDLG_FILTERSPEC{L"PNG 图像 (*.png)", L"*.png"}
                                          : COMDLG_FILTERSPEC{L"CSV 文件 (*.csv)", L"*.csv"};
    if (!check(dialog->SetOptions(options)) || !check(dialog->SetTitle(caption.toStdWString().c_str()))
        || !check(dialog->SetFileTypes(1, &filter)) || !check(dialog->SetFileTypeIndex(1))
        || !check(dialog->SetDefaultExtension(image ? L"png" : L"csv"))
        || !check(dialog->SetFileName(image ? L"waveform.png" : L"waveform.csv"))) {
        return {};
    }

    IShellItem *folderItem = nullptr;
    if (SUCCEEDED(SHCreateItemFromParsingName(QDir::toNativeSeparators(directory).toStdWString().c_str(), nullptr,
                                             IID_PPV_ARGS(&folderItem)))) {
        const std::unique_ptr<IShellItem, ReleaseComObject> folder(folderItem);
        dialog->SetFolder(folder.get());
    }
    if (!check(dialog->Show(reinterpret_cast<HWND>(parent->winId()))))
        return {};

    IShellItem *selectedItem = nullptr;
    if (!check(dialog->GetResult(&selectedItem)))
        return {};
    const std::unique_ptr<IShellItem, ReleaseComObject> selected(selectedItem);
    PWSTR path = nullptr;
    if (!check(selected->GetDisplayName(SIGDN_FILESYSPATH, &path)))
        return {};
    const auto freePath = qScopeGuard([path] { CoTaskMemFree(path); });
    return QDir::fromNativeSeparators(QString::fromWCharArray(path));
}
#endif

void showNodeStatus(QLabel &label, const QString &status)
{
    label.setText(status);
    label.setVisible(!status.isEmpty() && (!label.property("hideIdle").toBool()
        || (status != "等待输入" && status != "正在采集")));
}

QLabel *wrappedLabel(const QString &text, QWidget *parent)
{
    auto *label = new QLabel(text, parent);
    label->setTextFormat(Qt::PlainText);
    label->setWordWrap(true);
    label->setObjectName("secondaryLabel");
    return label;
}

class NumberEditor final : public QWidget {
public:
    NumberEditor(const ParameterDefinition &parameter, double maximum, double current, QWidget *parent)
        : QWidget(parent), spin(new InspectorField<QDoubleSpinBox>(this)), minus(new QToolButton(this)), plus(new QToolButton(this))
    {
        setObjectName("numberEditor");
        setAttribute(Qt::WA_StyledBackground);
        auto *row = new QHBoxLayout(this);
        row->setContentsMargins(4, 2, 3, 2);
        row->setSpacing(2);
        spin->setObjectName(parameter.id);
        spin->setAccessibleName(parameter.label);
        spin->setButtonSymbols(QAbstractSpinBox::NoButtons);
        spin->setDecimals(parameter.decimals);
        spin->setRange(parameter.minimum, maximum);
        spin->setStepType(QAbstractSpinBox::AdaptiveDecimalStepType);
        spin->setValue(current);
        spin->setKeyboardTracking(false);
        spin->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
        spin->setMinimumWidth(67);
        row->addWidget(spin, 1);

        minus->setObjectName("numberMinus");
        plus->setObjectName("numberPlus");
        minus->setText("−");
        plus->setText("+");
        minus->setToolTip(QString("减小%1").arg(parameter.label));
        plus->setToolTip(QString("增大%1").arg(parameter.label));
        for (QToolButton *button : {minus, plus}) {
            button->setAccessibleName(button->toolTip());
            button->setFixedSize(26, 24);
            button->setFocusPolicy(Qt::TabFocus);
            button->setAutoRepeat(true);
            row->addWidget(button);
        }
        connect(minus, &QToolButton::clicked, spin, &QAbstractSpinBox::stepDown);
        connect(plus, &QToolButton::clicked, spin, &QAbstractSpinBox::stepUp);
        connect(spin, &QDoubleSpinBox::valueChanged, this, [this] { updateButtons(); });
        updateButtons();
        setFocusProxy(spin);
    }

    void updateButtons()
    {
        minus->setEnabled(spin->value() > spin->minimum());
        plus->setEnabled(spin->value() < spin->maximum());
    }

    QDoubleSpinBox *const spin;

private:
    QToolButton *const minus;
    QToolButton *const plus;
};

class ModuleDelegate final : public QStyledItemDelegate {
public:
    using QStyledItemDelegate::QStyledItemDelegate;

    void paint(QPainter *painter, const QStyleOptionViewItem &option, const QModelIndex &index) const override
    {
        QStyleOptionViewItem label(option);
        label.rect.adjust(0, 0, -30, 0);
        QStyledItemDelegate::paint(painter, label, index);
    }
};

class PortSelector final : public WorkspaceComboBox {
public:
    PortSelector(bool camera, QWidget *parent) : WorkspaceComboBox(parent), camera(camera)
    {
        setObjectName("serialPortSelector");
        setEditable(true);
        setInsertPolicy(NoInsert);
        setCompleter(nullptr);
        lineEdit()->setPlaceholderText(camera ? "自动检测" : "选择或输入");
    }

    void showPopup() override
    {
        // Refresh on demand without replacing a manually entered port.
        const QString text = currentText();
        {
            const QSignalBlocker hold(this);
            clear();
            for (const auto &port : availableSerialPorts(camera)) {
                addItem(port.portName());
                setItemData(count() - 1, port.description(), Qt::ToolTipRole);
            }
            setCurrentIndex(findText(text));
            setEditText(text);
        }
        if (count())
            WorkspaceComboBox::showPopup();
        else
            QToolTip::showText(mapToGlobal(rect().bottomLeft()), "未发现串口", this);
    }

private:
    const bool camera;
};

}

MainWindow::MainWindow(QWidget *parent)
    : QMainWindow(parent), canvas(new Canvas(graph, this))
{
    setObjectName("workspaceWindow");
    const QString storedAppearance = QSettings().value(appearanceSetting).toString();
    if (storedAppearance == "light")
        appearance = Appearance::Light;
    else if (storedAppearance == "dark")
        appearance = Appearance::Dark;
    resize(1260, 740);
    setMinimumSize(780, 480);
    setDockNestingEnabled(true);
    setCentralWidget(canvas);
    createDockPanels();
    createActions();

    zoomStatus = new QLabel("100%", this);
    zoomStatus->setMinimumWidth(56);
    zoomStatus->setToolTip("滚轮缩放 · 中键或空格加左键平移 · Home 适配画布");
    zoomStatus->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    statusBar()->addPermanentWidget(zoomStatus);

    connect(canvas, &Canvas::graphChanged, this, &MainWindow::recordEdit);
    connect(canvas, &Canvas::topologyChanged, this, &MainWindow::syncGraph);
    connect(canvas, &Canvas::controlActivated, &runner, &GraphRunner::activateControl);
    connect(canvas, &Canvas::colorPicked, this, [this](const QUuid &id, const QColor &color) {
        setParameter(id, colorPort, color.name());
        if (inspectedNode == id) {
            if (auto *line = inspectorDock->findChild<QLineEdit *>(colorPort)) {
                const QString format = graph.node(id)->parameters.value(colorInputFormat).toString();
                line->setText(canvas->colorPickerText(id, format));
            }
        }
    });
    connect(canvas, &Canvas::colorFormatPicked, this, [this](const QUuid &id, const QString &format) {
        setParameter(id, colorInputFormat, format);
    });
    connect(canvas, &Canvas::screenColorRequested, this, [this](const QUuid &id) {
        if (!pickScreenColor(this, [this, id](const QColor &color) { canvas->setColorPickerColor(id, color); }))
            statusBar()->showMessage("无法读取屏幕像素。", 4500);
    });
    connect(canvas, &Canvas::textEditRequested, this, &MainWindow::focusTextEditor);
    connect(canvas, &Canvas::fileBrowseRequested, this, &MainWindow::chooseFileBinding);
    connect(canvas, &Canvas::fileBindingRequested, this, [this](const QUuid &id, const QString &path) {
        setParameter(id, filePathParameter, path);
    });
    connect(&runner, &GraphRunner::controlStateChanged, canvas, &Canvas::setControlState);
    connect(canvas, &Canvas::selectionChanged, this, &MainWindow::refreshInspector);
    connect(canvas, &Canvas::message, this, [this](const QString &text) { statusBar()->showMessage(text, 4500); });
    connect(canvas, &Canvas::zoomChanged, this, [this](double percent) {
        zoomStatus->setText(QString::number(percent, 'f', percent < 1 ? 3 : 0) + '%');
    });
    connect(&runner, &GraphRunner::samplesReceived, canvas, &Canvas::sample);
    connect(&runner, &GraphRunner::textReceived, canvas, &Canvas::setNodeDisplayText);
    connect(&runner, &GraphRunner::spectrumReceived, canvas, &Canvas::setNodeSpectrum);
    const auto publishViewport = [this](const QUuid &id) {
        if (runner.hasWaveformReceivers(id))
            runner.publishWaveform(id, canvas->recordingViewport(id));
    };
    connect(canvas, &Canvas::recordingViewportChanged, this, publishViewport);
    connect(&runner, &GraphRunner::waveformRequested, this, publishViewport);
    connect(&runner, &GraphRunner::recordingFileSourceChanged, canvas, &Canvas::setRecordingFileSource);
    connect(&runner, &GraphRunner::recordingFileDestinationChanged, this, [this](const QUuid &id, const QString &path) {
        if (path.isEmpty())
            recordingFileDestinations.remove(id);
        else
            recordingFileDestinations.insert(id, path);
        if (id == inspectedNode)
            QTimer::singleShot(0, this, [this, id] { if (id == inspectedNode) refreshInspector(); });
    });
    connect(canvas, &Canvas::recordingCsvLoaded, this, [this](const QUuid &id, const QString &path, bool success,
                                                            const QString &error, bool fromFilePort) {
        if (success) {
            if (const Node *node = graph.node(id); !fromFilePort && node && node->parameters.value("csvPath").toString() != path)
                setParameter(id, "csvPath", path);
            statusBar()->showMessage(QString("已从 %1 读取波形").arg(QFileInfo(path).fileName()), 4500);
        } else {
            statusBar()->showMessage(QString("读取 %1 失败：%2").arg(QFileInfo(path).fileName(), error), 8500);
        }
        if (id == inspectedNode)
            refreshInspector();
    });
    connect(canvas, &Canvas::displayTextPresented, this, [this](const QUuid &id, const QString &text) {
        if (textDisplayPreview && id == inspectedNode)
            textDisplayPreview->setPlainText(text);
    });
    serialPreviewTimer.setSingleShot(true);
    serialPreviewTimer.setInterval(80);
    connect(&serialPreviewTimer, &QTimer::timeout, this, &MainWindow::refreshSerialPreview);
    connect(&runner, &GraphRunner::serialReceived, this, [this](const QUuid &id, const QByteArray &bytes) {
        auto &history = serialHistory[id];
        if (bytes.size() >= serialPreviewLimit) {
            history = bytes.right(serialPreviewLimit);
        } else {
            history.append(bytes);
            if (history.size() > serialPreviewLimit)
                history.remove(0, history.size() - serialPreviewLimit);
        }
        if (serialPreview && id == inspectedNode && !serialPreviewTimer.isActive())
            serialPreviewTimer.start();
    });
    connect(&runner, &GraphRunner::statusChanged, canvas, &Canvas::setNodeStatus);
    connect(&runner, &GraphRunner::imageReceived, canvas, &Canvas::setNodeImage);
    connect(&runner, &GraphRunner::statusChanged, this, [this](const QUuid &id, const QString &status) {
        if (nodeStatus && id == inspectedNode)
            showNodeStatus(*nodeStatus, status);
    });
    connect(&runner, &GraphRunner::failed, this, &MainWindow::showFailure);
    connect(QApplication::styleHints(), &QStyleHints::colorSchemeChanged, this, [this] {
        if (appearance == Appearance::System)
            refreshAppearance();
    }, Qt::QueuedConnection);
#ifdef Q_OS_WIN
    connect(qApp, &QApplication::applicationStateChanged, this, [this](Qt::ApplicationState state) {
        if (state == Qt::ApplicationActive && appearance == Appearance::System)
            refreshAppearance();
    });
#endif

    canvas->rebuild();
    refreshInspector();
    applyAppearancePreference();
    updateTitle();
#ifdef FANTASYHOST_OPENGL
    canvas->setOpenGLViewport(true, false);
#endif
#ifdef Q_OS_WIN
    if (headerMenu) {
        winId();
        updateNativeFrame();
    }
#endif
    restoreWindowState();
    canvas->setFocus();
    QTimer::singleShot(0, canvas, &Canvas::fitGraph);
    QTimer::singleShot(0, this, &MainWindow::restoreLastProject);
}

MainWindow::~MainWindow()
{
    runner.reset();
    disconnect(canvas, nullptr, this, nullptr);
}

void MainWindow::createActions()
{
#ifdef Q_OS_WIN
    const bool integrated = QGuiApplication::platformName() == "windows";
#else
    const bool integrated = false;
#endif
    QMenuBar *menu = integrated ? new QMenuBar(this) : menuBar();
    menu->setObjectName("workspaceMenu");
    auto *file = menu->addMenu("工程(&F)");
    QAction *newAction = file->addAction("新建工程", this, [this] {
        if (confirmReplace())
            setProject({});
    });
    newAction->setShortcut(QKeySequence::New);
    QAction *openAction = file->addAction("打开工程…", this, &MainWindow::chooseProject);
    openAction->setShortcut(QKeySequence::Open);
    QAction *importAction = file->addAction("导入工程…", this, &MainWindow::importProject);
    importAction->setToolTip("把另一个工程的模块加入当前画布");
    QAction *saveAction = file->addAction("保存工程", this, [this] { saveProject(); });
    saveAction->setShortcut(QKeySequence::Save);
    file->addAction("另存为…", this, [this] { saveProject(true); })->setShortcut(QKeySequence::SaveAs);
    file->addSeparator();
    QAction *quit = file->addAction("退出", this, &QWidget::close);
    quit->setMenuRole(QAction::QuitRole);
    quit->setShortcut(QKeySequence::Quit);

    auto *edit = menu->addMenu("编辑(&E)");
    undoAction = edit->addAction("撤销", this, [this] { stepHistory(-1); });
    undoAction->setObjectName("undo");
    undoAction->setShortcuts(QKeySequence::Undo);
    redoAction = edit->addAction("重做", this, [this] { stepHistory(1); });
    redoAction->setObjectName("redo");
    QList<QKeySequence> redoKeys = QKeySequence::keyBindings(QKeySequence::Redo);
    const QKeySequence shiftZ(Qt::CTRL | Qt::SHIFT | Qt::Key_Z);
    if (!redoKeys.contains(shiftZ))
        redoKeys.append(shiftZ);
    redoAction->setShortcuts(redoKeys);
    updateHistoryActions();

    auto *view = menu->addMenu("视图(&V)");
    QAction *fit = view->addAction("适配画布", canvas, &Canvas::fitGraph);
    fit->setShortcut(Qt::Key_Home);
    auto *appearanceMenu = view->addMenu("外观");
    auto *appearanceGroup = new QActionGroup(appearanceMenu);
    const struct { Appearance mode; QString title; QString setting; } choices[]{
        {Appearance::System, "跟随系统", "system"}, {Appearance::Light, "浅色", "light"},
        {Appearance::Dark, "深色", "dark"},
    };
    for (const auto &choice : choices) {
        QAction *action = appearanceMenu->addAction(choice.title);
        action->setObjectName("appearance-" + choice.setting);
        action->setCheckable(true);
        appearanceGroup->addAction(action);
        action->setChecked(appearance == choice.mode);
        connect(action, &QAction::triggered, this, [this, mode = choice.mode, value = choice.setting] {
            appearance = mode;
            QSettings().setValue(appearanceSetting, value);
            applyAppearancePreference();
        });
    }
#ifdef FANTASYHOST_OPENGL
    auto *openGL = view->addAction("画布使用 OpenGL");
    openGL->setObjectName("openGLViewport");
    openGL->setCheckable(true);
    openGL->setToolTip("切换画布绘制后端");
    connect(openGL, &QAction::triggered, canvas, [this](bool enabled) {
        QTimer::singleShot(0, canvas, [this, enabled] { canvas->setOpenGLViewport(enabled); });
    });
    connect(canvas, &Canvas::openGLViewportChanged, openGL, &QAction::setChecked);
#endif
    view->addSeparator();
    for (QDockWidget *dock : findChildren<QDockWidget *>())
        view->addAction(dock->toggleViewAction());

    QToolBar *bar = integrated ? new QToolBar("工程工具栏", this) : addToolBar("工程工具栏");
    bar->setObjectName("projectToolbar");
    bar->setMovable(false);
    bar->setToolButtonStyle(integrated ? Qt::ToolButtonIconOnly : Qt::ToolButtonTextBesideIcon);
    bar->setIconSize(integrated ? QSize(16, 16) : QSize(18, 18));
    actionIcons = {{newAction, WorkspaceIcon::New}, {openAction, WorkspaceIcon::Open},
                   {saveAction, WorkspaceIcon::Save}, {undoAction, WorkspaceIcon::Undo},
                   {redoAction, WorkspaceIcon::Redo}, {fit, WorkspaceIcon::Fit}};
    newAction->setIconText("新建");
    openAction->setIconText("打开");
    saveAction->setIconText("保存");
    bar->addActions({newAction, openAction, saveAction});
    bar->addSeparator();
    bar->addActions({undoAction, redoAction});
    bar->addSeparator();
    bar->addAction(fit);
#ifdef Q_OS_WIN
    if (integrated)
        createWindowHeader(menu, bar);
#endif
}

#ifdef Q_OS_WIN
void MainWindow::createWindowHeader(QMenuBar *menu, QToolBar *toolbar)
{
    setAttribute(Qt::WA_TranslucentBackground);
    headerMenu = menu;
    headerToolbar = toolbar;
    auto *header = new WindowHeader(this);
    header->setObjectName("workspaceHeader");
    header->setAttribute(Qt::WA_StyledBackground);
    header->setFixedHeight(30);
    auto *layout = new QHBoxLayout(header);
    layout->setContentsMargins(7, 1, 5, 1);
    layout->setSpacing(4);
    if (!windowIcon().isNull()) {
        auto *icon = new QLabel(header);
        icon->setPixmap(windowIcon().pixmap(QSize(20, 20), devicePixelRatioF()));
        icon->setAttribute(Qt::WA_TransparentForMouseEvents);
        layout->addWidget(icon, 0, Qt::AlignVCenter);
    }
    menu->setNativeMenuBar(false);
    layout->addWidget(menu, 0, Qt::AlignVCenter);
    layout->addWidget(toolbar);

    workspaceTitle = new QLabel(header);
    workspaceTitle->setTextFormat(Qt::PlainText);
    workspaceTitle->setObjectName("workspaceTitle");
    workspaceTitle->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    workspaceTitle->setAlignment(Qt::AlignCenter);
    workspaceTitle->setAttribute(Qt::WA_TransparentForMouseEvents);
    layout->addWidget(workspaceTitle, 1);

    setMenuWidget(header);
}

void MainWindow::updateNativeFrame()
{
    const WId id = internalWinId();
    if (!headerMenu || !id)
        return;

    const auto hwnd = reinterpret_cast<HWND>(id);
    const BOOL dark = darkAppearance.value_or(false);
    if (id != titleBarWindow) {
        titleBarWindow = id;
        windowsTitleBar = WindowsTitleBar::create(id);
    }
    if (windowsTitleBar) {
        windowsTitleBar->setTheme(dark);
        updateCaptionLayout();
        return;
    }

    DwmSetWindowAttribute(hwnd, immersiveDarkModeAttribute, &dark, sizeof(dark));
    const QColor surface = themeColors(dark).surface;
    const COLORREF captionColor = RGB(surface.red(), surface.green(), surface.blue());
    DwmSetWindowAttribute(hwnd, captionColorAttribute, &captionColor, sizeof(captionColor));
    const MARGINS margins{0, 0, qCeil(menuWidget()->height() * devicePixelRatioF()), 0};
    const WId previousFrame = extendedFrame;
    extendedFrame = !isFullScreen() && SUCCEEDED(DwmExtendFrameIntoClientArea(hwnd, &margins)) ? id : 0;
    if (extendedFrame != previousFrame) {
        SetWindowPos(hwnd, nullptr, 0, 0, 0, 0,
                     SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    }
    updateCaptionLayout();
}

void MainWindow::updateCaptionLayout()
{
    auto *header = static_cast<WindowHeader *>(menuWidget());
    if (!header)
        return;
    if (windowsTitleBar) {
        const auto metrics = windowsTitleBar->updateLayout();
        const qreal scale = devicePixelRatioF();
        header->setFixedHeight(qCeil(metrics.height / scale));
        header->layout()->setContentsMargins(qCeil(metrics.leftInset / scale) + 7, 1,
                                              qCeil(metrics.rightInset / scale) + 4, 1);
        header->setCaptionBounds({});
        header->layout()->activate();

        const QRect interactive = headerMenu->geometry().united(headerToolbar->geometry());
        const QPoint origin = header->mapTo(this, QPoint());
        const int left = qCeil((origin.x() + interactive.left()) * scale);
        const int right = qCeil((origin.x() + interactive.right() + 1) * scale);
        const int dragRight = qFloor((origin.x() + header->width()) * scale) - metrics.rightInset;
        const int top = qCeil(origin.y() * scale);
        windowsTitleBar->setDragRegions(QRect(metrics.leftInset, top, left - metrics.leftInset, metrics.height),
                                         QRect(right, top, dragRight - right, metrics.height));
        return;
    }
    int overhang = 0;
    if (isMaximized() && extendedFrame) {
        const auto hwnd = reinterpret_cast<HWND>(extendedFrame);
        MONITORINFO monitor{};
        monitor.cbSize = sizeof(monitor);
        POINT origin{};
        if (GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &monitor)
            && ClientToScreen(hwnd, &origin))
            overhang = qMax(0L, monitor.rcWork.top - origin.y);
    }
    const int extra = qRound(overhang / devicePixelRatioF());

    int reserved = 0;
    int caption = 30;
    QRect hole;
    if (extendedFrame && !isMinimized()) {
        const auto hwnd = reinterpret_cast<HWND>(extendedFrame);
        RECT buttons{}, frame{}, client{};
        POINT origin{};
        if (SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_CAPTION_BUTTON_BOUNDS, &buttons, sizeof(buttons)))
            && buttons.right > buttons.left && GetWindowRect(hwnd, &frame) && GetClientRect(hwnd, &client)
            && ClientToScreen(hwnd, &origin)) {
            const int width = qMax(0L, origin.x + client.right - frame.left - buttons.left);
            reserved = qCeil(width / devicePixelRatioF());
            caption = qCeil((buttons.bottom - buttons.top) / devicePixelRatioF());
            hole = QRect(header->width() - reserved, extra, reserved, caption);
        }
    }
    header->setFixedHeight(caption + extra + 1);
    header->layout()->setContentsMargins(7, extra + 1, reserved + 4, 1);
    header->setCaptionBounds(hole);
}

bool MainWindow::event(QEvent *event)
{
    const bool handled = QMainWindow::event(event);
    if (event->type() == QEvent::WinIdChange && !internalWinId()) {
        windowsTitleBar.reset();
        titleBarWindow = 0;
        extendedFrame = 0;
    }
    if (event->type() == QEvent::WindowStateChange && pendingFrame.isValid() && !isMaximized())
        QTimer::singleShot(0, this, &MainWindow::applyPendingWindowState);
    if (headerMenu && (event->type() == QEvent::WinIdChange || event->type() == QEvent::Show
#if QT_VERSION >= QT_VERSION_CHECK(6, 6, 0)
                       || event->type() == QEvent::DevicePixelRatioChange
#endif
                       || event->type() == QEvent::WindowStateChange))
        QTimer::singleShot(0, this, &MainWindow::updateNativeFrame);
    else if (headerMenu && event->type() == QEvent::Resize)
        QTimer::singleShot(0, this, &MainWindow::updateCaptionLayout);
    return handled;
}

bool MainWindow::nativeEvent(const QByteArray &eventType, void *message, qintptr *result)
{
    const auto &msg = *static_cast<MSG *>(message);
    if (appearance == Appearance::System && (msg.message == WM_SETTINGCHANGE || msg.message == WM_THEMECHANGED))
        QTimer::singleShot(0, this, &MainWindow::refreshAppearance);
    if (headerMenu && msg.message == WM_DWMCOMPOSITIONCHANGED)
        QTimer::singleShot(0, this, &MainWindow::updateNativeFrame);
    if (extendedFrame != reinterpret_cast<WId>(msg.hwnd) || !extendedFrame || isFullScreen())
        return QMainWindow::nativeEvent(eventType, message, result);

    LRESULT dwmResult = 0;
    if (DwmDefWindowProc(msg.hwnd, msg.message, msg.wParam, msg.lParam, &dwmResult)) {
        *result = dwmResult;
        return true;
    }
    if (msg.message == WM_NCCALCSIZE && msg.wParam) {
        // DWM needs the top edge of the client at the window's top for native caption hit testing.
        // Keep the other insets so maximized content stays within the monitor's work area.
        auto &client = reinterpret_cast<NCCALCSIZE_PARAMS *>(msg.lParam)->rgrc[0];
        const LONG top = client.top;
        DefWindowProcW(msg.hwnd, msg.message, msg.wParam, msg.lParam);
        client.top = top;
        *result = 0;
        return true;
    }
    if (msg.message == WM_NCHITTEST) {
        POINT point{GET_X_LPARAM(msg.lParam), GET_Y_LPARAM(msg.lParam)};
        if (ScreenToClient(msg.hwnd, &point)) {
            if (!IsZoomed(msg.hwnd)) {
                const UINT dpi = GetDpiForWindow(msg.hwnd);
                const int border = GetSystemMetricsForDpi(SM_CYSIZEFRAME, dpi)
                    + GetSystemMetricsForDpi(SM_CXPADDEDBORDER, dpi);
                if (point.y < border) {
                    const int corner = GetSystemMetricsForDpi(SM_CXSIZEFRAME, dpi);
                    RECT client{};
                    if (GetClientRect(msg.hwnd, &client)) {
                        *result = point.x < corner ? HTTOPLEFT : point.x >= client.right - corner ? HTTOPRIGHT : HTTOP;
                        return true;
                    }
                }
            }
            const qreal scale = devicePixelRatioF();
            const QPoint position(qFloor(point.x / scale), qFloor(point.y / scale));
            const QPoint inHeader = menuWidget()->mapFrom(this, position);
            if (menuWidget()->rect().contains(inHeader)) {
                *result = headerMenu->geometry().contains(inHeader) || headerToolbar->geometry().contains(inHeader)
                    ? HTCLIENT : HTCAPTION;
                return true;
            }
        }
    }
    return QMainWindow::nativeEvent(eventType, message, result);
}
#endif

void MainWindow::applyAppearancePreference()
{
#if QT_VERSION >= QT_VERSION_CHECK(6, 8, 0)
    const auto scheme = appearance == Appearance::System ? Qt::ColorScheme::Unknown
        : appearance == Appearance::Dark ? Qt::ColorScheme::Dark : Qt::ColorScheme::Light;
    QApplication::styleHints()->setColorScheme(scheme);
#endif
    refreshAppearance();
}

void MainWindow::refreshAppearance()
{
    const auto systemScheme = QApplication::styleHints()->colorScheme();
    bool dark = appearance == Appearance::Dark;
    if (appearance == Appearance::System) {
        dark = systemScheme == Qt::ColorScheme::Dark || (systemScheme == Qt::ColorScheme::Unknown
            && QApplication::style()->standardPalette().color(QPalette::Window).lightness() < 128);
#ifdef Q_OS_WIN
        if (headerMenu)
            dark = windowsAppUsesDarkTheme().value_or(dark);
#endif
    }
    if (darkAppearance == dark)
        return;
    darkAppearance = dark;
    const ThemeColors &colors = themeColors(dark);
    QApplication::setPalette(themePalette(colors));
    setStyleSheet(workspaceStyle(colors));
    canvas->setTheme(colors);
    for (const auto &[action, symbol] : actionIcons)
        action->setIcon(workspaceIcon(symbol, colors.text));
    for (const auto &[button, symbol] : dockIcons)
        button->setIcon(workspaceIcon(symbol, colors.muted));
#ifdef Q_OS_WIN
    updateNativeFrame();
#endif
    const QIcon addIcon = workspaceIcon(WorkspaceIcon::Add, colors.muted);
    for (int row = 0; row < library->count(); ++row) {
        QListWidgetItem *item = library->item(row);
        const QString id = item->data(Qt::UserRole).toString();
        item->setIcon(workspaceIcon(moduleIcons.value(id, WorkspaceIcon::Module), colors.muted));
        library->itemWidget(item)->findChild<QToolButton *>()->setIcon(addIcon);
    }
    if (auto *empty = inspectorDock->findChild<QLabel *>("emptySelection"))
        empty->setPixmap(workspaceIcon(WorkspaceIcon::Settings, colors.disabled).pixmap(QSize(32, 32)));
}

void MainWindow::createDockHeader(QDockWidget *dock)
{
    auto *header = new QWidget(dock);
    header->setObjectName("dockHeader");
    header->setAttribute(Qt::WA_StyledBackground);
    auto *layout = new QHBoxLayout(header);
    layout->setContentsMargins(14, 7, 8, 5);
    layout->setSpacing(2);
    auto *title = new QLabel(dock->windowTitle(), header);
    title->setObjectName("dockTitle");
    title->setAttribute(Qt::WA_TransparentForMouseEvents);
    layout->addWidget(title, 1);
    auto *floating = new QToolButton(header);
    floating->setToolTip("停靠或浮动面板");
    floating->setAccessibleName(floating->toolTip());
    auto *close = new QToolButton(header);
    close->setToolTip("隐藏面板");
    close->setAccessibleName(close->toolTip());
    dockIcons.append({floating, WorkspaceIcon::Float});
    dockIcons.append({close, WorkspaceIcon::Close});
    for (QToolButton *button : {floating, close}) {
        button->setFixedSize(25, 25);
        button->setIconSize(QSize(16, 16));
        button->setFocusPolicy(Qt::StrongFocus);
        layout->addWidget(button);
    }
    connect(floating, &QToolButton::clicked, dock, [dock] { dock->setFloating(!dock->isFloating()); });
    connect(close, &QToolButton::clicked, dock, &QDockWidget::close);
    dock->setTitleBarWidget(header);
}

void MainWindow::createDockPanels()
{
    auto *libraryDock = new QDockWidget("模块库", this);
    libraryDock->setObjectName("libraryDock");
    libraryDock->setAllowedAreas(Qt::LeftDockWidgetArea | Qt::RightDockWidgetArea);
    auto *libraryPane = new QWidget(libraryDock);
    libraryPane->setObjectName("libraryPane");
    libraryPane->setAttribute(Qt::WA_StyledBackground);
    auto *libraryLayout = new QVBoxLayout(libraryPane);
    libraryLayout->setContentsMargins(9, 3, 9, 12);
    library = new QListWidget(libraryPane);
    library->setObjectName("moduleLibrary");
    library->setAccessibleName("模块库");
    library->setIconSize(QSize(18, 18));
    library->setSpacing(1);
    library->setUniformItemSizes(true);
    library->setItemDelegate(new ModuleDelegate(library));
    library->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    library->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    for (const ModuleDefinition &definition : moduleDefinitions()) {
        auto *item = new QListWidgetItem(definition.name, library);
        item->setData(Qt::UserRole, definition.id);
        item->setToolTip(definition.name + "\n" + definition.description);
        item->setSizeHint(QSize(112, 34));
        auto *row = new QWidget(library);
        auto *layout = new QHBoxLayout(row);
        layout->setContentsMargins(0, 0, 3, 0);
        auto *add = new QToolButton(row);
        add->setObjectName("addModule");
        add->setToolTip("添加" + definition.name);
        add->setAccessibleName(add->toolTip());
        add->setFocusPolicy(Qt::NoFocus);
        add->setFixedSize(26, 26);
        add->setIconSize({16, 16});
        layout->addStretch();
        layout->addWidget(add);
        library->setItemWidget(item, row);
        connect(add, &QToolButton::clicked, this, [this, item] {
            library->setCurrentItem(item);
            canvas->addModule(item->data(Qt::UserRole).toString());
        });
    }
    libraryLayout->addWidget(library, 1);
    connect(library, &QListWidget::itemActivated, this, [this](QListWidgetItem *item) {
        canvas->addModule(item->data(Qt::UserRole).toString());
    });
    libraryPane->setMinimumWidth(158);
    libraryDock->setWidget(libraryPane);
    createDockHeader(libraryDock);
    addDockWidget(Qt::LeftDockWidgetArea, libraryDock);

    inspectorDock = new QDockWidget("参数", this);
    inspectorDock->setObjectName("inspectorDock");
    inspectorDock->setAllowedAreas(Qt::LeftDockWidgetArea | Qt::RightDockWidgetArea);
    inspectorScroll = new QScrollArea(inspectorDock);
    auto *scroll = inspectorScroll;
    scroll->setObjectName("inspectorScroll");
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setMinimumWidth(196);
    auto *inspector = new QWidget(scroll);
    inspector->setObjectName("inspectorPane");
    inspector->setAttribute(Qt::WA_StyledBackground);
    inspectorLayout = new QVBoxLayout(inspector);
    inspectorLayout->setContentsMargins(12, 8, 12, 12);
    inspectorLayout->setSpacing(10);
    scroll->setWidget(inspector);
    inspectorDock->setWidget(scroll);
    createDockHeader(inspectorDock);
    addDockWidget(Qt::RightDockWidgetArea, inspectorDock);
    resizeDocks({libraryDock, inspectorDock}, {222, 284}, Qt::Horizontal);
}

void MainWindow::focusTextEditor(const QUuid &id)
{
    if (canvas->selectedNode() != id)
        canvas->selectNode(id);
    inspectorDock->show();
    inspectorDock->raise();
    if (auto *editor = inspectorDock->findChild<QPlainTextEdit *>("textTemplateInput"))
        editor->setFocus(Qt::OtherFocusReason);
    else if (textDisplayPreview)
        textDisplayPreview->setFocus(Qt::OtherFocusReason);
}

void MainWindow::syncGraph()
{
    runner.sync(graph);
    const auto removed = [this](auto it) { return !graph.node(it.key()); };
    recordingFileDestinations.removeIf(removed);
    serialHistory.removeIf(removed);
    // Only park drafts for cards leaving the graph. Other editors keep their latest text.
    const auto parkDrafts = [&](auto &drafts, auto &parked) {
        drafts.removeIf([&](auto it) {
            if (!removed(it))
                return false;
            parked.insert(it.key(), it.value());
            return true;
        });
    };
    parkDrafts(serialDrafts, history[historyIndex].serialDrafts);
    parkDrafts(textTemplateDrafts, history[historyIndex].templateDrafts);
    for (auto &id : activeCsvDestinations) {
        if (!graph.node(id))
            id = QUuid{};
    }
    const bool canAddApi = !graph.hasWebApi();
    for (int row = 0; row < library->count(); ++row) {
        auto *item = library->item(row);
        if (item->data(Qt::UserRole).toString() == webApiType) {
            if (item->flags().testFlag(Qt::ItemIsEnabled) == canAddApi)
                break;
            item->setFlags(item->flags().setFlag(Qt::ItemIsEnabled, canAddApi));
            library->itemWidget(item)->setEnabled(canAddApi);
            break;
        }
    }
}

void MainWindow::refreshInspector()
{
    const auto selected = canvas->selectedNode();
    if (inspectedNode != selected)
        inspectorScroll->verticalScrollBar()->setValue(0);
    serialPreviewTimer.stop();
    parameterForm = nullptr;
    serialSend = nullptr;
    serialClear = nullptr;
    serialPreview = nullptr;
    serialInput = nullptr;
    textDisplayPreview = nullptr;
    openMvForms.clear();
    while (QLayoutItem *item = inspectorLayout->takeAt(0)) {
        delete item->widget();
        delete item;
    }
    inspectedNode = selected;
    nodeStatus = nullptr;
    const Node *node = graph.node(inspectedNode);
    QWidget *pane = inspectorLayout->parentWidget();
    if (!node) {
        const int connections = canvas->selectedConnectionCount();
        const int modules = canvas->scene()->selectedItems().size() - connections;
        auto *icon = new QLabel(pane);
        icon->setObjectName("emptySelection");
        icon->setPixmap(workspaceIcon(WorkspaceIcon::Settings, themeColors(darkAppearance.value_or(false)).disabled)
                            .pixmap(QSize(32, 32)));
        inspectorLayout->addStretch(1);
        inspectorLayout->addWidget(icon, 0, Qt::AlignHCenter);
        QStringList summary;
        if (modules)
            summary.append(QString("%1 个模块").arg(modules));
        if (connections)
            summary.append(QString("%1 条连线").arg(connections));
        auto *selection = wrappedLabel(summary.isEmpty() ? "未选中模块" : summary.join(" · "), pane);
        selection->setAlignment(Qt::AlignCenter);
        inspectorLayout->addWidget(selection);
        inspectorLayout->addStretch(2);
        return;
    }

    const ModuleDefinition &definition = *moduleDefinition(node->type);
    const QUuid id = node->id;
    auto *name = wrappedLabel(definition.name, pane);
    name->setObjectName("inspectorName");
    QFont font = name->font();
    font.setBold(true);
    font.setPointSizeF(font.pointSizeF() + 3);
    name->setFont(font);
    inspectorLayout->addWidget(name);
    name->setToolTip(definition.description);
    if (definition.id == webApiType) {
        createWebApiControls(pane, *node);
        inspectorLayout->addStretch();
        return;
    }
    if (definition.id == fileModuleType) {
        createFileControls(pane, *node);
        inspectorLayout->addStretch();
        return;
    }
    if (!definition.displaysText && definition.id != colorPickerType) {
        nodeStatus = wrappedLabel({}, pane);
        nodeStatus->setAccessibleName("模块状态");
        nodeStatus->setProperty("hideIdle", definition.recordsWaveform || definition.scope);
        showNodeStatus(*nodeStatus, runner.status(id));
        inspectorLayout->addWidget(nodeStatus);
    }
    if (definition.displaysPlainText) {
        textDisplayPreview = new QPlainTextEdit(canvas->nodeDisplayText(id), pane);
        textDisplayPreview->setObjectName("textDisplayPreview");
        textDisplayPreview->setAccessibleName("文本内容");
        textDisplayPreview->setReadOnly(true);
        textDisplayPreview->setMinimumHeight(180);
        inspectorLayout->addWidget(textDisplayPreview, 1);
        if (definition.id == textDisplayType)
            return;
    }
    if (definition.scope)
        createScopeControls(pane, id);
    else if (definition.recordsWaveform)
        createRecorderControls(pane, id);
    const bool camera = definition.id == openMvType;
    if (camera) {
        const bool cameraOpen = runner.isOpen(id);
        auto *toggle = new QPushButton(cameraOpen ? "断开相机" : "连接相机", pane);
        toggle->setObjectName("cameraToggle");
        toggle->setProperty("portOpen", cameraOpen);
        connect(toggle, &QPushButton::clicked, this, [this, id] { toggleDevice(id); });
        inspectorLayout->addWidget(toggle);
        if (cameraOpen && node->parameters.value("source") == "builtin") {
            auto *apply = new QPushButton("应用相机设置", pane);
            apply->setObjectName("openMvApply");
            connect(apply, &QPushButton::clicked, this, [this, id] {
                commitInspectorEdits();
                QString error;
                if (runner.applyParameters(id, error))
                    statusBar()->clearMessage();
                else
                    statusBar()->showMessage(error, 8500);
            });
            inspectorLayout->addWidget(apply);
        }
    } else if (definition.manualOpen && definition.id != "serial") {
        auto *toggle = new QPushButton(runner.isOpen(id) ? "停止模块" : "启动模块", pane);
        connect(toggle, &QPushButton::clicked, this, [this, id] { toggleDevice(id); });
        inspectorLayout->addWidget(toggle);
    }

    if (definition.parameters.isEmpty()) {
        inspectorLayout->addStretch();
        return;
    }
    const auto makeForm = [](QWidget *parent) {
        auto *form = new QFormLayout(parent);
        form->setContentsMargins(0, 0, 0, 0);
        form->setSpacing(6);
        form->setRowWrapPolicy(QFormLayout::WrapLongRows);
        form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
        return form;
    };
    auto *mainFormPane = new QWidget(pane);
    parameterForm = makeForm(mainFormPane);
    inspectorLayout->addWidget(mainFormPane);
    for (const auto &parameter : definition.parameters) {
        if (definition.recordsWaveform && parameter.id == "csvPath")
            continue;
        if (definition.id == "serial" && (parameter.id == "rxFormat" || parameter.id == "txFormat" || parameter.id == "lineEnding"))
            continue;
        if (!camera || parameter.section.isEmpty()) {
            addParameterEditor(parameterForm, *node, parameter);
            continue;
        }
        if (openMvForms.contains(parameter.section))
            continue;
        auto *section = new QWidget(pane);
        auto *layout = new QVBoxLayout(section);
        layout->setContentsMargins(0, 0, 0, 0);
        layout->setSpacing(6);
        auto *toggle = new QToolButton(section);
        toggle->setObjectName("openMvSection");
        toggle->setText(parameter.section);
        toggle->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
        toggle->setCheckable(true);
        toggle->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        const bool expanded = openMvExpanded.value(parameter.section, openMvForms.isEmpty());
        toggle->setChecked(expanded);
        toggle->setArrowType(expanded ? Qt::DownArrow : Qt::RightArrow);
        layout->addWidget(toggle);
        auto *fields = new QWidget(section);
        openMvForms.insert(parameter.section, makeForm(fields));
        layout->addWidget(fields);
        fields->setVisible(expanded);
        connect(toggle, &QToolButton::toggled, section, [this, id, toggle, fields](bool show) {
            openMvExpanded.insert(toggle->text(), show);
            toggle->setArrowType(show ? Qt::DownArrow : Qt::RightArrow);
            fields->setVisible(show);
            if (const Node *current = graph.node(id); show && current)
                refreshParameterRows(*current);
        });
        inspectorLayout->addWidget(section);
    }
    if (definition.id == "serial")
        createSerialControls(pane, *node);
    refreshParameterRows(*node);
    inspectorLayout->addStretch();
}

void MainWindow::addParameterEditor(QFormLayout *form, const Node &node, const ParameterDefinition &parameter)
{
    const auto &definition = *moduleDefinition(node.type);
    const QUuid id = node.id;
    QWidget *formPane = form->parentWidget();
    const QJsonValue current = node.parameters.value(parameter.id);
    QWidget *editor = nullptr;
    if (parameter.kind == ParameterKind::TextTemplate) {
        editor = createTextTemplateEditor(formPane, node, parameter);
        form->addRow(new QLabel(parameter.label, formPane));
        form->addRow(editor);
        return;
    } else if (definition.id == "serial" && parameter.id == "baud") {
        auto *baud = new WorkspaceComboBox(formPane);
        baud->setEditable(true);
        baud->setInsertPolicy(QComboBox::NoInsert);
        baud->lineEdit()->setInputMethodHints(Qt::ImhDigitsOnly);
        baud->setCompleter(nullptr);
        for (int rate : {1200, 2400, 4800, 9600, 19200, 38400, 57600, 115200, 230400, 460800, 921600, 1000000, 2000000})
            baud->addItem(QString::number(rate), rate);
        baud->setCurrentIndex(baud->findData(current.toInt()));
        baud->setEditText(QString::number(current.toInt()));
        connect(baud, &QComboBox::activated, this, [this, id, baud](int row) { setParameter(id, "baud", baud->itemData(row).toInt()); });
        connect(baud->lineEdit(), &QLineEdit::editingFinished, this, [this, id, baud, parameter] {
            const int rate = baud->currentText().toInt();
            if (acceptsParameter(parameter, rate)) {
                setParameter(id, "baud", rate);
            } else if (const Node *current = graph.node(id)) {
                baud->setEditText(QString::number(current->parameters.value("baud").toInt()));
                statusBar()->showMessage("波特率超出范围，已恢复原值。", 4500);
            }
        });
        editor = baud;
    } else if (node.type == colorPickerType && parameter.id == colorPort) {
        auto *line = new QLineEdit(canvas->colorPickerText(id, node.parameters.value(colorInputFormat).toString()), formPane);
        connect(line, &QLineEdit::editingFinished, this, [this, id, line] {
            const Node *picker = graph.node(id);
            if (!picker)
                return;
            const QString format = picker->parameters.value(colorInputFormat).toString();
            const QColor color = parseColorText(line->text(), format);
            if (!color.isValid()) {
                line->setText(canvas->colorPickerText(id, format));
                statusBar()->showMessage("颜色格式无效，请检查分量与取值范围。", 4500);
                return;
            }
            canvas->setColorPickerColor(id, color);
        });
        editor = line;
    } else if (parameter.kind == ParameterKind::Color) {
        auto *button = new QPushButton(formPane);
        showColor(*button, QColor(current.toString()));
        connect(button, &QPushButton::clicked, this, [this, id, key = parameter.id, button] {
            const QPointer<QPushButton> editor(button);
            const QColor color = QColorDialog::getColor(QColor(button->text()), this, "选择 RGB 颜色",
                                                        QColorDialog::DontUseNativeDialog);
            if (color.isValid() && editor) {
                setParameter(id, key, color.name());
                showColor(*editor, color);
            }
        });
        editor = button;
    } else if (parameter.kind == ParameterKind::Number) {
        const double maximum = definition.scope && parameter.id == "triggerChannel"
            ? scopeChannels(node.parameters) : parameter.maximum;
        auto *number = new NumberEditor(parameter, maximum, current.toDouble(), formPane);
        if (definition.id == openMvType && parameter.id == "previewJpegQuality")
            number->spin->setSpecialValueText("自动");
        if (definition.id == openMvType && parameter.id == "captureFps")
            number->spin->setSpecialValueText("默认");
        if (definition.id == "spectrum" && parameter.id == "spectrumChannel")
            number->spin->setSpecialValueText("全部");
        if (definition.id == "spectrum" && parameter.id == "maxFrequency")
            number->spin->setSpecialValueText("自动");
        connect(number->spin, &QDoubleSpinBox::valueChanged, this, [this, id, key = parameter.id](double value) { setParameter(id, key, value); });
        editor = number;
    } else if (parameter.kind == ParameterKind::Path) {
        auto *line = new QLineEdit(current.toString(), formPane);
        connect(line, &QLineEdit::editingFinished, this, [this, id, parameter, line] {
            if (const Node *stored = graph.node(id)) {
                if (acceptsParameter(parameter, line->text()))
                    setParameter(id, parameter.id, line->text());
                else
                    line->setText(stored->parameters.value(parameter.id).toString());
            }
        });
        editor = line;
    } else if (parameter.kind == ParameterKind::SerialPort) {
        auto *combo = new PortSelector(definition.id == openMvType, formPane);
        combo->setEditText(current.toString());
        const auto commit = [this, id, key = parameter.id, combo] {
            setParameter(id, key, combo->currentText());
        };
        connect(combo, &QComboBox::activated, this, commit);
        connect(combo->lineEdit(), &QLineEdit::editingFinished, this, commit);
        connect(combo, &QComboBox::currentTextChanged, this, [this, id](const QString &text) {
            if (serialSend && inspectedNode == id) {
                if (auto *toggle = inspectorDock->findChild<QPushButton *>("serialToggle"))
                    toggle->setEnabled(!text.trimmed().isEmpty());
            }
        });
        editor = combo;
    } else {
        auto *combo = new WorkspaceComboBox(formPane);
        for (const ParameterChoice &choice : parameter.choices)
            combo->addItem(choice.label, choice.value);
        combo->setCurrentIndex(combo->findData(current.toString()));
        connect(combo, &QComboBox::currentIndexChanged, this, [this, id, key = parameter.id, combo](int row) {
            if (row >= 0)
                setParameter(id, key, combo->itemData(row).toString());
        });
        editor = combo;
    }
    if (editor->objectName().isEmpty())
        editor->setObjectName(parameter.id);
    editor->setProperty("parameterId", parameter.id);
    editor->setAccessibleName(parameter.label);
    editor->setEnabled(!runner.isOpen(id) || parameter.live);
    form->addRow(parameter.label, editor);
    if (auto *label = qobject_cast<QLabel *>(form->labelForField(editor)))
        label->setWordWrap(true);
}

void MainWindow::refreshParameterRows(const Node &node)
{
    if (!parameterForm)
        return;
    const auto &settings = node.parameters;
    if (node.type == openMvType) {
        const auto &definition = *moduleDefinition(node.type);
        const bool builtin = settings.value("source") == "builtin";
        for (auto it = openMvForms.cbegin(); it != openMvForms.cend(); ++it) {
            QFormLayout *form = it.value();
            auto *fields = form->parentWidget();
            fields->parentWidget()->setVisible(builtin);
            if (!builtin || fields->isHidden())
                continue;
            // Collapsed sensor groups can contain dozens of editors. Build them on first expansion.
            if (!form->rowCount()) {
                for (const auto &parameter : definition.parameters) {
                    if (parameter.section == it.key())
                        addParameterEditor(form, node, parameter);
                }
            }
            for (int row = 0; row < form->rowCount(); ++row) {
                const auto key = form->itemAt(row, QFormLayout::FieldRole)->widget()->property("parameterId").toString();
                if (const auto *parameter = parameterDefinition(definition, key))
                    form->setRowVisible(row, openMvParameterVisible(*parameter, settings));
            }
        }
        return;
    }
    if (node.type != "filter" && node.type != "spectrum" && node.type != "scope")
        return;

    const bool stream = node.type == "filter" && settings.value("processType") == "stream";
    const auto mode = settings.value("filterMode");
    const bool band = mode == "bandpass" || mode == "bandstop";
    const bool fir = mode != "notch" && mode != "bypass";
    for (int row = 0; row < parameterForm->rowCount(); ++row) {
        const auto *field = parameterForm->itemAt(row, QFormLayout::FieldRole);
        const auto key = field->widget()->property("parameterId").toString();
        bool visible = true;
        if (node.type == "scope") {
            if (key == "voltsPerDivision" || key == "verticalOffset")
                visible = settings.value("verticalMode") == "manual";
            if (key == "triggerChannel")
                visible = scopeChannels(settings) > 1;
        } else if (key == "channels") {
            visible = stream || settings.value("inputLayout") == "ports";
        } else if (node.type == "filter") {
            if (key == "encoding" || key == "sampleRate")
                visible = stream;
            else if (key == "cutoff")
                visible = fir && !band;
            else if (key == "bandLow" || key == "bandHigh")
                visible = band;
            else if (key == "tapCount")
                visible = fir;
            else if (key == "notchFrequency" || key == "notchQ")
                visible = mode == "notch";
        }
        parameterForm->setRowVisible(row, visible);
    }
}

QWidget *MainWindow::createTextTemplateEditor(QWidget *parent, const Node &node, const ParameterDefinition &parameter)
{
    const QUuid id = node.id;
    const QString key = parameter.id;
    const auto limit = static_cast<qsizetype>(parameter.maximum);
    auto *section = new QWidget(parent);
    auto *layout = new QVBoxLayout(section);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(7);

    auto *editor = new QPlainTextEdit(section);
    editor->setObjectName("textTemplateInput");
    editor->setAccessibleName(parameter.label);
    editor->setPlaceholderText("例如 温度 {temperature} °C");
    editor->setFixedHeight(91);
    editor->setPlainText(textTemplateDrafts.value(id, node.parameters.value(key).toString()));
    layout->addWidget(editor);

    auto *limitMessage = wrappedLabel(QString("模板长度最多 %1 个字符。").arg(limit), section);
    layout->addWidget(limitMessage);
    auto *actions = new QHBoxLayout;
    auto *insert = new QPushButton("插入常量", section);
    insert->setObjectName("insertTextConstant");
    actions->addWidget(insert);
    auto *apply = new QPushButton("应用", section);
    apply->setObjectName("applyTextTemplate");
    actions->addWidget(apply);
    layout->addLayout(actions);

    connect(insert, &QPushButton::clicked, editor, [editor] {
        QTextCursor cursor = editor->textCursor();
        if (editor->toPlainText() == "{value}")
            cursor.select(QTextCursor::Document);
        cursor.insertText("{value=42}");
        cursor.movePosition(QTextCursor::Left);
        cursor.movePosition(QTextCursor::Left, QTextCursor::KeepAnchor, 2);
        editor->setTextCursor(cursor);
        editor->setFocus(Qt::OtherFocusReason);
    });
    auto *shortcut = new QShortcut(editor);
    shortcut->setKeys({QKeySequence(Qt::CTRL | Qt::Key_Return), QKeySequence(Qt::CTRL | Qt::Key_Enter)});
    apply->setToolTip(shortcut->key().toString(QKeySequence::NativeText));
    shortcut->setContext(Qt::WidgetShortcut);
    shortcut->setAutoRepeat(false);
    connect(shortcut, &QShortcut::activated, apply, &QPushButton::click);

    const auto refresh = [this, id, key, limit, editor, limitMessage, apply] {
        const Node *current = graph.node(id);
        if (!current)
            return;
        const QString text = editor->toPlainText();
        const bool changed = text != current->parameters.value(key).toString();
        const bool wasEmpty = textTemplateDrafts.isEmpty();
        if (changed)
            textTemplateDrafts.insert(id, text);
        else
            textTemplateDrafts.remove(id);
        if (wasEmpty != textTemplateDrafts.isEmpty())
            updateTitle();
        const bool canSend = !changed && !modulePorts(*moduleDefinition(current->type), current->parameters, true).isEmpty();
        limitMessage->setVisible(text.size() > limit);
        apply->setText(canSend ? "重新输出" : "应用");
        apply->setEnabled((changed && text.size() <= limit) || canSend);
    };
    connect(editor, &QPlainTextEdit::textChanged, this, refresh);
    connect(apply, &QPushButton::clicked, this, [this, id, key, editor, refresh] {
        const Node *current = graph.node(id);
        if (!current)
            return;
        const QString text = editor->toPlainText();
        if (current->parameters.value(key) == text) {
            runner.republishOutputs(id);
        } else {
            const QPointer<QPlainTextEdit> field(editor);
            setParameter(id, key, text);
            if (field)
                refresh();
        }
    });
    refresh();

    layout->addWidget(wrappedLabel("显示预览", section));
    textDisplayPreview = new QPlainTextEdit(canvas->nodeDisplayText(id), section);
    textDisplayPreview->setObjectName("textDisplayPreview");
    textDisplayPreview->setAccessibleName("显示预览");
    textDisplayPreview->setReadOnly(true);
    textDisplayPreview->setFixedHeight(74);
    layout->addWidget(textDisplayPreview);
    return section;
}

void MainWindow::createSerialControls(QWidget *pane, const Node &node)
{
    const QUuid id = node.id;
    auto *section = new QWidget(pane);
    auto *layout = new QVBoxLayout(section);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(6);
    const bool portOpen = runner.isOpen(id);
    auto *toggle = new QPushButton(portOpen ? "关闭串口" : "打开串口", section);
    toggle->setObjectName("serialToggle");
    toggle->setProperty("portOpen", portOpen);
    connect(toggle, &QPushButton::clicked, this, [this, id] { toggleDevice(id); });
    layout->addWidget(toggle);
    toggle->setEnabled(portOpen || !node.parameters.value("port").toString().trimmed().isEmpty());

    const auto choice = [this, section, &node, id](const QString &key) {
        const auto &parameter = *parameterDefinition(*moduleDefinition(node.type), key);
        auto *combo = new WorkspaceComboBox(section);
        combo->setObjectName(key);
        combo->setAccessibleName(parameter.label);
        combo->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
        for (const auto &option : parameter.choices) {
            const QString label = option.value == "hex" ? "HEX" : option.value == "text" ? "UTF-8" : option.label;
            combo->addItem(label, option.value);
        }
        combo->setCurrentIndex(combo->findData(node.parameters.value(key).toString()));
        combo->setToolTip(parameter.label);
        connect(combo, &QComboBox::currentIndexChanged, this, [this, combo, id, key] {
            setParameter(id, key, combo->currentData().toString());
        });
        return combo;
    };
    auto *receive = new QHBoxLayout;
    receive->addWidget(new QLabel("接收", section));
    receive->addWidget(choice("rxFormat"), 1);
    serialClear = new QPushButton("清空", section);
    serialClear->setAccessibleName("清空预览");
    connect(serialClear, &QPushButton::clicked, this, [this, id] {
        serialHistory.remove(id);
        refreshSerialPreview();
    });
    receive->addWidget(serialClear);
    layout->addLayout(receive);
    const QFont terminalFont = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    serialPreview = new QPlainTextEdit(section);
    serialPreview->setObjectName("serialPreview");
    serialPreview->setAccessibleName("接收预览");
    serialPreview->setFont(terminalFont);
    serialPreview->setReadOnly(true);
    serialPreview->setPlaceholderText("等待串口数据");
    serialPreview->setFixedHeight(94);
    layout->addWidget(serialPreview);
    auto *transmit = new QHBoxLayout;
    transmit->addWidget(new QLabel("发送", section));
    transmit->addWidget(choice("txFormat"), 1);
    transmit->addWidget(choice("lineEnding"), 1);
    layout->addLayout(transmit);
    serialInput = new QPlainTextEdit(section);
    serialInput->setObjectName("serialInput");
    serialInput->setAccessibleName("手动发送内容");
    serialInput->setFont(terminalFont);
    serialInput->setFixedHeight(60);
    serialInput->setPlainText(serialDrafts.value(id));
    connect(serialInput, &QPlainTextEdit::textChanged, this, [this, id, input = serialInput] {
        serialDrafts.insert(id, input->toPlainText());
        updateSerialActions();
    });
    layout->addWidget(serialInput);

    serialSend = new QPushButton("手动发送", section);
    serialSend->setObjectName("serialSendButton");
    connect(serialSend, &QPushButton::clicked, this, [this, id, input = serialInput] {
        QString message;
        if (runner.sendManual(id, input->toPlainText(), message))
            message = "数据已加入串口发送队列。";
        statusBar()->showMessage(message, 6000);
    });
    layout->addWidget(serialSend);
    inspectorLayout->addWidget(section);
    updateSerialActions();
    refreshSerialPreview();
}

void MainWindow::updateSerialActions()
{
    const Node *node = graph.node(inspectedNode);
    if (!node || !serialSend)
        return;
    const bool hex = node->parameters.value("txFormat") == "hex";
    serialInput->setPlaceholderText(hex ? "01 A0 FF" : "");
    serialSend->setEnabled(runner.isOpen(inspectedNode)
        && (!serialInput->document()->isEmpty() || node->parameters.value("lineEnding") != "none"));
}

void MainWindow::createFileControls(QWidget *pane, const Node &node)
{
    const QUuid id = node.id;
    auto *pathRow = new QWidget(pane);
    auto *pathLayout = new QHBoxLayout(pathRow);
    pathLayout->setContentsMargins(0, 0, 0, 0);
    auto *pathEdit = new QLineEdit(QDir::toNativeSeparators(node.parameters.value(filePathParameter).toString()), pathRow);
    pathEdit->setObjectName("filePath");
    pathEdit->setAccessibleName("文件路径");
    pathEdit->setPlaceholderText("输入文件路径");
    auto *browse = new QPushButton("浏览…", pathRow);
    browse->setObjectName("fileBrowse");
    pathLayout->addWidget(pathEdit, 1);
    pathLayout->addWidget(browse);
    connect(pathEdit, &QLineEdit::editingFinished, this, [this, id, pathEdit] {
        const Node *current = graph.node(id);
        if (!current)
            return;
        const QString path = QDir::fromNativeSeparators(pathEdit->text());
        const auto *parameter = parameterDefinition(*moduleDefinition(fileModuleType), filePathParameter);
        if (!acceptsParameter(*parameter, path) || (!path.isEmpty() && QFileInfo(path).isDir())) {
            pathEdit->setText(QDir::toNativeSeparators(current->parameters.value(filePathParameter).toString()));
            statusBar()->showMessage("请输入有效的文件路径。", 4500);
            return;
        }
        setParameter(id, filePathParameter, path);
    });
    connect(browse, &QPushButton::clicked, this, [this, id] { chooseFileBinding(id); });
    inspectorLayout->addWidget(pathRow);
}

void MainWindow::chooseFileBinding(const QUuid &id)
{
    const Node *node = graph.node(id);
    if (!node || node->type != fileModuleType)
        return;
    const QString path = QFileDialog::getOpenFileName(this, "选择绑定的文件", node->parameters.value(filePathParameter).toString());
    if (!path.isEmpty())
        setParameter(id, filePathParameter, path);
}

void MainWindow::createScopeControls(QWidget *pane, const QUuid &id)
{
    auto *section = new QWidget(pane);
    auto *layout = new QHBoxLayout(section);
    layout->setContentsMargins(0, 0, 0, 0);
    auto *pause = new QPushButton(canvas->scopePaused(id) ? "继续" : "暂停", section);
    pause->setObjectName("scopePause");
    auto *rearm = new QPushButton("重新触发", section);
    rearm->setObjectName("scopeRearm");
    connect(pause, &QPushButton::clicked, this, [this, id, pause] {
        const bool paused = !canvas->scopePaused(id);
        canvas->setScopePaused(id, paused);
        pause->setText(paused ? "继续" : "暂停");
    });
    connect(rearm, &QPushButton::clicked, this, [this, id, pause] {
        canvas->rearmScope(id);
        pause->setText("暂停");
    });
    layout->addWidget(pause);
    layout->addWidget(rearm);
    inspectorLayout->addWidget(section);
}

void MainWindow::createRecorderControls(QWidget *pane, const QUuid &id)
{
    const Node *node = graph.node(id);
    if (!node)
        return;
    const bool linkedDestination = hasRecordingFileDestination(id);
    const QString csvPath = linkedDestination ? recordingFileDestinations.value(id) : node->parameters.value("csvPath").toString();
    auto *section = new QWidget(pane);
    auto *layout = new QVBoxLayout(section);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(7);
    auto *samples = wrappedLabel({}, section);
    samples->setObjectName("recordedSamples");
    auto *follow = new QPushButton("跟随最新", section);
    follow->setObjectName("followRecording");
    follow->setCheckable(true);
    follow->setChecked(canvas->recordingFollowing(id));
    follow->setToolTip("将时间窗保持在最新采样处。关闭后可回看历史。");
    connect(follow, &QPushButton::clicked, canvas, [this, id](bool checked) { canvas->setRecordingFollowing(id, checked); });
    connect(canvas, &Canvas::recordingFollowChanged, follow, [id, follow](const QUuid &node, bool following) {
        if (node == id)
            follow->setChecked(following);
    });
    auto *state = new QHBoxLayout;
    state->addWidget(samples, 1);
    state->addWidget(follow);
    layout->addLayout(state);

    auto *fit = new QPushButton("显示全部", section);
    fit->setObjectName("fitRecording");
    fit->setToolTip("显示全部数据并暂停跟随");
    connect(fit, &QPushButton::clicked, canvas, [this, id] { canvas->fitRecording(id); });
    auto *clear = new QPushButton("清除记录", section);
    clear->setObjectName("clearRecording");
    connect(clear, &QPushButton::clicked, this, [this, id] {
        QMessageBox confirmation(QMessageBox::Question, "清除波形记录", "清除所有通道已记录的样本？新样本将从零开始记录。",
                                 QMessageBox::NoButton, this);
        auto *confirm = confirmation.addButton("清除记录", QMessageBox::DestructiveRole);
        auto *cancel = confirmation.addButton("取消", QMessageBox::RejectRole);
        confirmation.setDefaultButton(cancel);
        confirmation.setEscapeButton(cancel);
        confirmation.exec();
        if (confirmation.clickedButton() == confirm)
            canvas->clearRecording(id);
    });
    auto *viewActions = new QHBoxLayout;
    viewActions->addWidget(fit);
    viewActions->addWidget(clear);
    layout->addLayout(viewActions);

    auto *saveCsv = new QPushButton(csvPath.isEmpty() && !linkedDestination ? "保存 CSV…" : "保存 CSV", section);
    saveCsv->setObjectName("saveRecordingCsv");
    saveCsv->setToolTip(linkedDestination && csvPath.isEmpty() ? "先在相连的文件模块上绑定路径"
        : csvPath.isEmpty() ? "选择文件保存当前记录"
        : QString("保存到此 CSV 文件\n%1").arg(QDir::toNativeSeparators(csvPath)));
    connect(saveCsv, &QPushButton::clicked, this, [this, id] { saveRecordingCsv(id, false); });
    auto *more = new QPushButton("更多", section);
    more->setObjectName("recordingFileActions");
    more->setToolTip("更多文件操作");
    more->setAccessibleName(more->toolTip());
    auto *fileActions = new QMenu(more);
    fileActions->addAction("另存为 CSV…", this, [this, id] { saveRecordingCsv(id, true); });
    fileActions->addAction("导出视图为 PNG…", this, [this, id] { exportRecordingImage(id); });
    more->setMenu(fileActions);
    auto *csvActions = new QHBoxLayout;
    csvActions->addWidget(saveCsv, 1);
    csvActions->addWidget(more);
    layout->addLayout(csvActions);

    const bool destinationAvailable = !linkedDestination || !csvPath.isEmpty();
    const auto update = [samples, fit, clear, saveCsv, more, destinationAvailable](qint64 count) {
        samples->setText(QString("%1 个样本").arg(QLocale().toString(count)));
        fit->setEnabled(count > 0);
        clear->setEnabled(count > 0);
        saveCsv->setEnabled(count > 0 && destinationAvailable);
        more->setEnabled(count > 0);
    };
    update(canvas->recordingSampleCount(id));
    connect(canvas, &Canvas::recordingUpdated, section, [id, update](const QUuid &node, qint64 count) {
        if (id == node)
            update(count);
    });
    inspectorLayout->addWidget(section);
}

bool MainWindow::hasRecordingFileDestination(const QUuid &id) const
{
    const auto &edges = graph.connections();
    const Endpoint output{id, fileDestinationPort};
    return std::any_of(edges.cbegin(), edges.cend(), [&](const Connection &edge) { return edge.from == output; });
}

void MainWindow::saveRecordingCsv(const QUuid &id, bool saveAs)
{
    commitInspectorEdits();
    const Node *node = graph.node(id);
    if (!node || !moduleDefinition(node->type)->recordsWaveform || canvas->recordingSampleCount(id) == 0)
        return;
    const bool linkedDestination = !saveAs && hasRecordingFileDestination(id);
    QString path = saveAs ? QString()
        : linkedDestination ? recordingFileDestinations.value(id) : node->parameters.value("csvPath").toString();
    if (linkedDestination && path.isEmpty()) {
        statusBar()->showMessage("请先在相连的文件模块上绑定 CSV 导出路径。", 4500);
        return;
    }
    if (path.isEmpty()) {
        QString directory = node->parameters.value("csvPath").toString();
        directory = directory.isEmpty() ? recordingExportDirectory : QFileInfo(directory).absolutePath();
        if (!QFileInfo(directory).isDir())
            directory = QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation);
        if (!QFileInfo(directory).isDir())
            directory = QDir::homePath();
        const QString caption = saveAs ? "另存波形 CSV" : "保存波形 CSV";
#ifdef Q_OS_WIN
        QString dialogError;
        path = chooseWindowsExportFile(this, directory, caption, false, dialogError);
        if (!dialogError.isEmpty())
            QMessageBox::warning(this, "无法保存波形", dialogError);
#else
        QFileDialog dialog(this, caption, directory, csvFilter);
        dialog.setAcceptMode(QFileDialog::AcceptSave);
        dialog.setDefaultSuffix("csv");
        dialog.selectFile("waveform.csv");
        if (dialog.exec())
            path = dialog.selectedFiles().value(0);
#endif
        if (path.isEmpty())
            return;
    }
    const QFileInfo target(path);
    recordingExportDirectory = target.absolutePath();
    QString destination = QDir::cleanPath(target.absoluteFilePath());
#ifdef Q_OS_WIN
    destination = destination.toCaseFolded();
#endif
    if (activeCsvDestinations.contains(destination)) {
        statusBar()->showMessage("此文件正在保存，请选择其他文件。", 4500);
        return;
    }
    const auto reportError = [this, path](const QString &error) {
        QMessageBox message(QMessageBox::Warning, "无法保存波形", {}, QMessageBox::Ok, this);
        message.setTextFormat(Qt::PlainText);
        message.setText(QString("无法保存文件 %1\n\n%2").arg(QDir::toNativeSeparators(path), error));
        message.exec();
    };
    struct SaveResult { bool success = false; QString error; };
    const auto result = std::make_shared<SaveResult>();
    auto *worker = QThread::create([snapshot = canvas->recordingCsv(id), path, result] {
        result->success = snapshot.save(path, result->error);
    });
    activeCsvDestinations.insert(destination, id);
    worker->setParent(this);
    connect(worker, &QThread::finished, this, [this, result, destination, id, path, target, reportError, linkedDestination,
                                             generation = projectGeneration] {
        const QUuid owner = activeCsvDestinations.take(destination);
        if (!result->success) {
            reportError(result->error);
            return;
        }
        // Reopening a project or undoing a deletion can reuse the same node IDs.
        if (generation != projectGeneration || owner != id)
            return;
        if (const Node *current = graph.node(id); !linkedDestination && current && current->parameters.value("csvPath").toString() != path)
            setParameter(id, "csvPath", path);
        if (id == inspectedNode)
            refreshInspector();
        statusBar()->showMessage(QString("已保存至 %1").arg(target.fileName()), 4500);
    });
    connect(worker, &QThread::finished, worker, &QObject::deleteLater);
    worker->start();
    statusBar()->showMessage("正在保存波形数据…");
}

void MainWindow::exportRecordingImage(const QUuid &id)
{
    QString directory = recordingExportDirectory;
    if (!QFileInfo(directory).isDir())
        directory = QStandardPaths::writableLocation(QStandardPaths::PicturesLocation);
    if (!QFileInfo(directory).isDir())
        directory = QDir::homePath();
    QString path;
#ifdef Q_OS_WIN
    QString dialogError;
    path = chooseWindowsExportFile(this, directory, "导出当前波形视图", true, dialogError);
    if (!dialogError.isEmpty())
        QMessageBox::warning(this, "无法导出波形", dialogError);
#else
    QFileDialog dialog(this, "导出当前波形视图", directory, "PNG 图像 (*.png)");
    dialog.setAcceptMode(QFileDialog::AcceptSave);
    dialog.setDefaultSuffix("png");
    dialog.selectFile("waveform.png");
    if (dialog.exec())
        path = dialog.selectedFiles().value(0);
#endif
    if (path.isEmpty())
        return;
    const QFileInfo target(path);
    recordingExportDirectory = target.absolutePath();
    QString error;
    if (!canvas->exportRecordingImage(id, path, error)) {
        QMessageBox message(QMessageBox::Warning, "无法导出波形", {}, QMessageBox::Ok, this);
        message.setTextFormat(Qt::PlainText);
        message.setText(QString("无法保存文件 %1\n\n%2").arg(QDir::toNativeSeparators(path), error));
        message.exec();
        return;
    }
    statusBar()->showMessage("当前波形视图已导出", 4500);
}

void MainWindow::refreshSerialPreview()
{
    const Node *node = graph.node(inspectedNode);
    if (!node || !serialPreview || !serialInput)
        return;
    serialClear->setEnabled(!serialHistory.value(inspectedNode).isEmpty());
    const bool hex = node->parameters.value("rxFormat").toString() == "hex";
    const QString preview = formatSerialOutput(serialHistory.value(inspectedNode), hex);
    QScrollBar *scroll = serialPreview->verticalScrollBar();
    const int oldPosition = scroll->value();
    const bool follow = oldPosition == scroll->maximum();
    serialPreview->setPlainText(preview);
    scroll->setValue(follow ? scroll->maximum() : oldPosition);
}

void MainWindow::setParameter(const QUuid &id, const QString &parameter, const QJsonValue &value)
{
    QList<QUuid> removed;
    if (!graph.setParameter(id, parameter, value, &removed))
        return;
    const Node &node = *graph.node(id);
    runner.updateParameters(node);
    canvas->updateNodeSettings(node, removed);
    if (inspectedNode == id && node.type == fileModuleType && parameter == filePathParameter) {
        if (auto *path = inspectorDock->findChild<QLineEdit *>("filePath"))
            path->setText(QDir::toNativeSeparators(value.toString()));
    }
    if (inspectedNode == id && node.type == colorPickerType && parameter == colorInputFormat) {
        const QString format = node.parameters.value(colorInputFormat).toString();
        if (auto *combo = inspectorDock->findChild<QComboBox *>(colorInputFormat)) {
            const QSignalBlocker hold(combo);
            combo->setCurrentIndex(combo->findData(format));
        }
        if (auto *line = inspectorDock->findChild<QLineEdit *>(colorPort))
            line->setText(canvas->colorPickerText(id, format));
    }
    if (parameter == "channels" && inspectedNode == id && moduleDefinition(node.type)->scope) {
        if (auto *trigger = inspectorLayout->parentWidget()->findChild<QDoubleSpinBox *>("triggerChannel")) {
            const QSignalBlocker hold(trigger);
            trigger->setMaximum(scopeChannels(node.parameters));
            trigger->setValue(node.parameters.value("triggerChannel").toInt());
            static_cast<NumberEditor *>(trigger->parentWidget())->updateButtons();
        }
    }
    if (inspectedNode == id && parameter == "rxFormat")
        refreshSerialPreview();
    if (inspectedNode == id && (parameter == "txFormat" || parameter == "lineEnding"))
        updateSerialActions();
    if (inspectedNode == id && (node.type == openMvType || parameter == "inputLayout"
        || parameter == "processType" || parameter == "filterMode" || parameter == "verticalMode" || parameter == "channels"))
        refreshParameterRows(node);
    if (!removed.isEmpty()) {
        runner.sync(graph);
        statusBar()->showMessage(QString("端口已变更，已移除 %1 条连线。").arg(removed.size()), 6500);
    }
}

void MainWindow::toggleDevice(const QUuid &id)
{
    commitInspectorEdits();
    if (runner.isOpen(id)) {
        runner.close(id);
    } else {
        QString error;
        if (!runner.open(id, error)) {
            showFailure(id, error);
            return;
        }
    }
    canvas->setFailedNode(id, false);
    QTimer::singleShot(0, this, [this, id] { if (id == inspectedNode) refreshInspector(); });
    statusBar()->clearMessage();
}

void MainWindow::commitInspectorEdits()
{
    canvas->finishEdit();
    QWidget *focused = QApplication::focusWidget();
    if (focused && inspectorDock->isAncestorOf(focused)
        && (qobject_cast<QLineEdit *>(focused) || qobject_cast<QAbstractSpinBox *>(focused)
            || qobject_cast<QComboBox *>(focused))) {
        const QPointer<QWidget> editor(focused);
        canvas->setFocus(Qt::OtherFocusReason);
        if (editor && editor->isVisible() && editor->isEnabled())
            editor->setFocus(Qt::OtherFocusReason);
    }
}

void MainWindow::showFailure(const QUuid &id, const QString &message)
{
    canvas->setFailedNode(id, true);
    QTimer::singleShot(0, this, [this, id] { if (id == inspectedNode) refreshInspector(); });
    statusBar()->showMessage(message, 8500);
}

void MainWindow::setProject(Graph next, const QString &path)
{
    ++projectGeneration;
    runner.reset();
    recordingFileDestinations.clear();
    serialHistory.clear();
    serialDrafts.clear();
    textTemplateDrafts.clear();
    graph = std::move(next);
    projectPath = path;
    history = {ProjectState{graph}};
    historyIndex = savedIndex = 0;
    updateHistoryActions();
    updateTitle();
    canvas->rebuild();
    syncGraph();
    canvas->fitGraph();
    refreshInspector();
    canvas->setFocus();
}

void MainWindow::chooseProject()
{
    const QString path = QFileDialog::getOpenFileName(this, "打开工程", projectPath, projectFilter);
    if (!path.isEmpty())
        openProject(path);
}

void MainWindow::openProject(const QString &path)
{
    Graph opened;
    QString error;
    if (!Graph::load(path, opened, error)) {
        QMessageBox::warning(this, "无法打开工程", error);
        return;
    }
    commitInspectorEdits();
    const bool hadEdits = projectModified();
    if (confirmReplace()) {
        // Saving in the prompt may have just replaced the file we parsed above.
        if (hadEdits && !projectModified() && QFileInfo(path) == QFileInfo(projectPath))
            opened = graph;
        setProject(std::move(opened), QFileInfo(path).absoluteFilePath());
        statusBar()->showMessage("工程已打开", 3200);
    }
}

void MainWindow::importProject()
{
    const QString path = QFileDialog::getOpenFileName(this, "导入工程", projectPath, projectFilter);
    if (path.isEmpty())
        return;
    Graph imported;
    QString error;
    if (!Graph::load(path, imported, error)) {
        QMessageBox::warning(this, "无法导入工程", error);
        return;
    }
    if (imported.nodes().isEmpty()) {
        statusBar()->showMessage("工程中没有可导入的模块。", 4500);
        return;
    }
    const auto topLeftOf = [](const Graph &source) {
        QPointF topLeft;
        bool first = true;
        for (const Node &node : source.nodes()) {
            if (first) {
                topLeft = node.position;
                first = false;
            } else {
                topLeft.setX(std::min(topLeft.x(), node.position.x()));
                topLeft.setY(std::min(topLeft.y(), node.position.y()));
            }
        }
        return topLeft;
    };
    const bool wasEmpty = graph.nodes().isEmpty();
    QPointF target = topLeftOf(imported);
    if (!wasEmpty) {
        const QRectF bounds = canvas->contentBounds();
        target.setX(bounds.right() + 120);
        target.setY(bounds.top());
    }
    QList<QUuid> added;
    if (!graph.insertGraph(imported, target, &added, error)) {
        QMessageBox::warning(this, "无法导入工程", error);
        return;
    }
    canvas->addInsertedNodes(added);
    if (wasEmpty)
        canvas->fitGraph();
    statusBar()->showMessage(QString("已导入 %1 个模块").arg(added.size()), 4500);
}

void MainWindow::restoreLastProject()
{
    if (QCoreApplication::arguments().size() > 1)
        return;
    const QString path = QSettings().value(lastProjectSetting).toString();
    if (path.isEmpty() || !QFileInfo(path).isFile())
        return;
    if (projectModified() || !projectPath.isEmpty())
        return;
    Graph opened;
    QString error;
    if (!Graph::load(path, opened, error)) {
        statusBar()->showMessage(QString("无法打开上次的工程：%1").arg(error), 8500);
        return;
    }
    setProject(std::move(opened), path);
    statusBar()->showMessage("已打开上次的工程", 3200);
}

bool MainWindow::saveProject(bool saveAs)
{
    commitInspectorEdits();
    QString path = projectPath;
    if (saveAs || path.isEmpty()) {
        QFileDialog dialog(this, "保存工程", path, projectFilter);
        dialog.setAcceptMode(QFileDialog::AcceptSave);
        dialog.setDefaultSuffix("fhgraph");
        if (!dialog.exec())
            return false;
        path = dialog.selectedFiles().first();
    }
    QString error;
    if (!graph.save(path, error)) {
        QMessageBox::warning(this, "无法保存工程", error);
        return false;
    }
    projectPath = QFileInfo(path).absoluteFilePath();
    savedIndex = historyIndex;
    updateTitle();
    statusBar()->showMessage(textTemplateDrafts.isEmpty() ? "工程已保存"
        : QString("工程已保存，%1 份未应用的模板草稿未写入").arg(textTemplateDrafts.size()), 4500);
    return true;
}

bool MainWindow::confirmReplace()
{
    commitInspectorEdits();
    const bool modified = projectModified();
    const bool drafts = !textTemplateDrafts.isEmpty();
    if (!modified && !drafts)
        return true;
    const QString prompt = drafts ? QString("有 %1 份模板草稿尚未应用。").arg(textTemplateDrafts.size())
                                  : QString("当前工程有未保存的改动。");
    QMessageBox dialog(QMessageBox::Question, "保存工程", prompt, QMessageBox::NoButton, this);
    QPushButton *save = nullptr;
    if (modified)
        save = dialog.addButton(drafts ? "保存工程并放弃草稿" : "保存", QMessageBox::AcceptRole);
    auto *discard = dialog.addButton(drafts ? (modified ? "放弃全部改动" : "放弃草稿") : "放弃改动",
                                     QMessageBox::DestructiveRole);
    auto *cancel = dialog.addButton(drafts ? "返回编辑" : "取消", QMessageBox::RejectRole);
    dialog.setDefaultButton(drafts ? cancel : save);
    dialog.setEscapeButton(cancel);
    dialog.exec();
    if (dialog.clickedButton() == discard)
        return true;
    if (save && dialog.clickedButton() == save)
        return saveProject();
    if (!textTemplateDrafts.isEmpty()) {
        const auto id = textTemplateDrafts.contains(inspectedNode) ? inspectedNode : textTemplateDrafts.constBegin().key();
        focusTextEditor(id);
    }
    return false;
}

void MainWindow::recordEdit()
{
    if (graph == history.at(historyIndex).graph)
        return;
    // Graph's maps are implicitly shared. Only an edited map detaches on the next edit.
    constexpr qsizetype maxEdits = 100;
    history.resize(historyIndex + 1);
    if (savedIndex > historyIndex)
        savedIndex = -1;
    history.append(ProjectState{graph});
    if (history.size() > maxEdits + 1) {
        history.removeFirst();
        if (savedIndex >= 0)
            --savedIndex;
    }
    historyIndex = history.size() - 1;
    updateHistoryActions();
    updateTitle();
}

void MainWindow::stepHistory(int direction)
{
    canvas->setFocus(Qt::OtherFocusReason);
    canvas->finishEdit();
    const qsizetype target = historyIndex + direction;
    if (target < 0 || target >= history.size())
        return;
    const Graph &next = history.at(target).graph;
    QList<QUuid> changedParameters;
    for (const Node &node : next.nodes()) {
        const Node *old = graph.node(node.id);
        if (!old || node.parameters == old->parameters)
            continue;
        auto *api = runner.webApi(node.id);
        if (runner.isOpen(node.id) || (api && !api->baseUrl().isEmpty())) {
            const auto &definition = *moduleDefinition(node.type);
            for (const auto &parameter : definition.parameters) {
                if (!parameter.live && node.parameters.value(parameter.id) != old->parameters.value(parameter.id)) {
                    statusBar()->showMessage(QString("请先停止%1，再更改%2。").arg(definition.name, parameter.label), 4500);
                    return;
                }
            }
        }
        changedParameters.append(node.id);
    }

    const Graph previous = graph;
    graph = next;
    canvas->restoreGraph(previous);
    for (const QUuid &id : changedParameters)
        runner.updateParameters(*graph.node(id));
    syncGraph();
    historyIndex = target;
    serialDrafts.insert(std::exchange(history[target].serialDrafts, {}));
    textTemplateDrafts.insert(std::exchange(history[target].templateDrafts, {}));
    // Moving a card should leave any local text editing history intact.
    if (inspectedNode.isNull() || inspectedNode != canvas->selectedNode() || changedParameters.contains(inspectedNode)
        || !previous.connections().isSharedWith(graph.connections()))
        refreshInspector();
    updateHistoryActions();
    updateTitle();
    statusBar()->showMessage(direction < 0 ? "已撤销" : "已重做", 1800);
}

void MainWindow::updateHistoryActions()
{
    undoAction->setEnabled(historyIndex > 0);
    redoAction->setEnabled(historyIndex + 1 < history.size());
}

void MainWindow::updateTitle()
{
    const QString name = projectPath.isEmpty() ? QString("未命名工程") : QFileInfo(projectPath).completeBaseName();
    const QString appName = QApplication::applicationDisplayName();
    setWindowTitle(QString("%1[*]  |  %2").arg(name, appName));
    setWindowModified(projectModified() || !textTemplateDrafts.isEmpty());
#ifdef Q_OS_WIN
    if (workspaceTitle)
        workspaceTitle->setText(name + (isWindowModified() ? " *" : "") + "  ·  " + appName);
#endif
}

void MainWindow::restoreWindowState()
{
    const QSettings settings;
    restoreState(settings.value(windowLayoutSetting).toByteArray());
    const bool maximized = settings.value(windowMaximizedSetting).toBool();
    const QRect stored = settings.value(windowGeometrySetting).toRect();
    const QRect bounded = boundedWindowGeometry(stored);
    if (bounded.isValid())
        setGeometry(bounded);
#ifdef Q_OS_WIN
    if (bounded == stored) {
        if (const auto hwnd = reinterpret_cast<HWND>(internalWinId())) {
            const QRect frame = settings.value(windowFrameSetting).toRect();
            const qreal savedRatio = settings.value(windowFrameRatioSetting).toDouble();
            if (frame.isValid() && savedRatio > 0) {
                const qreal factor = devicePixelRatioF() / savedRatio;
                const QRect target(qRound(frame.x() * factor), qRound(frame.y() * factor),
                                   qRound(frame.width() * factor), qRound(frame.height() * factor));
                SetWindowPos(hwnd, nullptr, target.x(), target.y(), target.width(), target.height(),
                             SWP_NOZORDER | SWP_NOACTIVATE);
                if (maximized) {
                    // Qt maximizes through its own frame math, which is a few pixels off for a DWM
                    // caption, so remember the frame to reapply when the window is restored.
                    pendingFrame = target;
                }
            }
        }
    }
#endif
    if (maximized)
        setWindowState(windowState() | Qt::WindowMaximized);
}

#ifdef Q_OS_WIN
void MainWindow::applyPendingWindowState()
{
    if (pendingFrame.isValid() && !isMaximized() && !isMinimized() && !isFullScreen()) {
        if (const auto hwnd = reinterpret_cast<HWND>(internalWinId()))
            SetWindowPos(hwnd, nullptr, pendingFrame.x(), pendingFrame.y(), pendingFrame.width(),
                         pendingFrame.height(), SWP_NOZORDER | SWP_NOACTIVATE);
        pendingFrame = {};
    }
}
#endif

void MainWindow::closeEvent(QCloseEvent *event)
{
    if (confirmReplace()) {
        const bool maximized = isMaximized();
        const bool rememberNormal = maximized || isMinimized();
        QSettings settings;
        settings.setValue(windowGeometrySetting, rememberNormal ? normalGeometry() : geometry());
#ifdef Q_OS_WIN
        if (const auto hwnd = reinterpret_cast<HWND>(internalWinId())) {
            settings.setValue(windowFrameSetting, windowFrameRect(hwnd, rememberNormal));
            settings.setValue(windowFrameRatioSetting, devicePixelRatioF());
        }
#endif
        settings.setValue(windowMaximizedSetting, maximized);
        settings.setValue(windowLayoutSetting, saveState());
        if (projectPath.isEmpty())
            settings.remove(lastProjectSetting);
        else
            settings.setValue(lastProjectSetting, QFileInfo(projectPath).absoluteFilePath());
        settings.sync();
        runner.reset();
        event->accept();
    } else {
        event->ignore();
    }
}
