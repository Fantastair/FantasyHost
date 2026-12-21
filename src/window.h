#pragma once

#include "graph.h"
#include "runner.h"
#include "theme.h"

#include <QMainWindow>
#include <QHash>
#include <QTimer>
#include <memory>
#include <optional>
#include <utility>

class Canvas;
class QAction;
class QDockWidget;
class QFormLayout;
class QLabel;
class QListWidget;
class QPlainTextEdit;
class QScrollArea;
class QPushButton;
class QToolButton;
class QVBoxLayout;
class QMenuBar;
class QToolBar;
#ifdef Q_OS_WIN
class WindowsTitleBar;
#endif

class MainWindow : public QMainWindow {
    Q_OBJECT

public:
    explicit MainWindow(QWidget *parent = nullptr);
    ~MainWindow() override;
    void openProject(const QString &path);

protected:
    void closeEvent(QCloseEvent *event) override;
#ifdef Q_OS_WIN
    bool event(QEvent *event) override;
    bool nativeEvent(const QByteArray &eventType, void *message, qintptr *result) override;
#endif

private:
    enum class Appearance { System, Light, Dark };

    void createActions();
#ifdef Q_OS_WIN
    void createWindowHeader(QMenuBar *menu, QToolBar *toolbar);
    void updateNativeFrame();
    void updateCaptionLayout();
#endif
    void createDockPanels();
    void createDockHeader(QDockWidget *dock);
    void restoreWindowState();
#ifdef Q_OS_WIN
    void applyPendingWindowState();
#endif
    void applyAppearancePreference();
    void refreshAppearance();
    void refreshInspector();
    void focusTextEditor(const QUuid &id);
    void addParameterEditor(QFormLayout *form, const Node &node, const ParameterDefinition &parameter);
    void refreshParameterRows(const Node &node);
    void syncGraph();
    void createSerialControls(QWidget *pane, const Node &node);
    void createFileControls(QWidget *pane, const Node &node);
    void createWebApiControls(QWidget *pane, const Node &node);
    void chooseFileBinding(const QUuid &id);
    void createScopeControls(QWidget *pane, const QUuid &id);
    void createRecorderControls(QWidget *pane, const QUuid &id);
    bool hasRecordingFileDestination(const QUuid &id) const;
    void exportRecordingImage(const QUuid &id);
    void saveRecordingCsv(const QUuid &id, bool saveAs);
    QWidget *createTextTemplateEditor(QWidget *parent, const Node &node, const ParameterDefinition &parameter);
    void refreshSerialPreview();
    void updateSerialActions();
    void commitInspectorEdits();
    void setParameter(const QUuid &id, const QString &parameter, const QJsonValue &value);
    void toggleDevice(const QUuid &id);
    void showFailure(const QUuid &id, const QString &message);
    void setProject(Graph next, const QString &path = {});
    void chooseProject();
    void importProject();
    void restoreLastProject();
    bool saveProject(bool saveAs = false);
    bool confirmReplace();
    void recordEdit();
    void stepHistory(int direction);
    bool projectModified() const { return historyIndex != savedIndex; }
    void updateHistoryActions();
    void updateTitle();

    struct ProjectState {
        Graph graph;
        QHash<QUuid, QString> serialDrafts;
        QHash<QUuid, QString> templateDrafts;
    };
    Graph graph;
    QList<ProjectState> history{ProjectState{}};
    qsizetype historyIndex = 0;
    qsizetype savedIndex = 0;
    QAction *undoAction = nullptr;
    QAction *redoAction = nullptr;
    GraphRunner runner;
    Canvas *canvas;
    QListWidget *library = nullptr;
    QDockWidget *inspectorDock = nullptr;
    QScrollArea *inspectorScroll = nullptr;
    QVBoxLayout *inspectorLayout = nullptr;
    QFormLayout *parameterForm = nullptr;
    QLabel *nodeStatus = nullptr;
    QLabel *zoomStatus = nullptr;
#ifdef Q_OS_WIN
    QLabel *workspaceTitle = nullptr;
    QMenuBar *headerMenu = nullptr;
    QToolBar *headerToolbar = nullptr;
    WId extendedFrame = 0;
    WId titleBarWindow = 0;
    std::unique_ptr<WindowsTitleBar> windowsTitleBar;
#endif
    QPlainTextEdit *serialPreview = nullptr;
    QPlainTextEdit *serialInput = nullptr;
    QPushButton *serialSend = nullptr;
    QPushButton *serialClear = nullptr;
    QPlainTextEdit *textDisplayPreview = nullptr;
    QHash<QUuid, QByteArray> serialHistory;
    QHash<QUuid, QString> serialDrafts;
    QHash<QUuid, QString> textTemplateDrafts;
    QMap<QString, QFormLayout *> openMvForms;
    QMap<QString, bool> openMvExpanded;
    QHash<QString, QUuid> activeCsvDestinations;
    QHash<QUuid, QString> recordingFileDestinations;
    QTimer serialPreviewTimer;
    quint64 projectGeneration = 0;
    QUuid inspectedNode;
    QString projectPath;
    QString recordingExportDirectory;
    QList<std::pair<QAction *, WorkspaceIcon>> actionIcons;
    QList<std::pair<QToolButton *, WorkspaceIcon>> dockIcons;
    Appearance appearance = Appearance::System;
    std::optional<bool> darkAppearance;
    QRect pendingFrame;
};
