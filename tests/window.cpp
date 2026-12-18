#include "window.h"
#include "canvas.h"

#include <QApplication>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QDockWidget>
#include <QDoubleSpinBox>
#include <QLineEdit>
#include <QLabel>
#include <QListWidget>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QSettings>
#include <QTableWidget>
#include <QTemporaryDir>
#include <QTest>
#include <QToolButton>

class WindowTests : public QObject {
    Q_OBJECT
    std::unique_ptr<MainWindow> window;
    Canvas *canvas;
    QScrollArea *scroll;

    template<class T> T *field(const QString &name)
    {
        auto *widget = window->findChild<T *>(name);
        if (!widget)
            qFatal("Missing control: %s", qPrintable(name));
        return widget;
    }

    void checkInspector()
    {
        // Wrapping rows and showing the vertical scrollbar can relayout the pane twice.
        QTest::qWait(1);
        QTRY_COMPARE(scroll->horizontalScrollBar()->maximum(), 0);
    }

    void add(const QString &type, bool keyboard = false)
    {
        auto *library = field<QListWidget>("moduleLibrary");
        auto *item = library->findItems(moduleDefinition(type)->name, Qt::MatchExactly).value(0);
        QVERIFY(item);
        library->scrollToItem(item);
        const auto count = canvas->scene()->items().size();
        if (keyboard) {
            library->setFocus();
            library->setCurrentItem(item);
            QTest::keyClick(library, Qt::Key_Return);
        } else {
            auto *button = library->itemWidget(item)->findChild<QToolButton *>("addModule");
            QVERIFY(button && button->isEnabled());
            QTest::mouseClick(button, Qt::LeftButton);
        }
        QTRY_COMPARE(canvas->scene()->items().size(), count + 1);
        QVERIFY(!canvas->selectedNode().isNull());
        checkInspector();
    }

private Q_SLOTS:
    void init()
    {
        window = std::make_unique<MainWindow>();
        canvas = window->findChild<Canvas *>();
        QVERIFY(canvas);
#ifdef FANTASYHOST_OPENGL
        canvas->setOpenGLViewport(false, false);
#endif
        scroll = field<QScrollArea>("inspectorScroll");
        window->resize(window->minimumSize());
        window->show();
        window->resizeDocks({field<QDockWidget>("inspectorDock")}, {196}, Qt::Horizontal);
        QTRY_VERIFY(window->isActiveWindow());
    }

    void cleanup() { window.reset(); }

    void filterForm()
    {
        add("filter");
        auto *process = field<QComboBox>("processType");
        QVERIFY(!field<QDoubleSpinBox>("sampleRate")->isVisible());
        process->setFocus();
        QTest::keyClick(process, Qt::Key_Down);
        QTRY_VERIFY(field<QDoubleSpinBox>("sampleRate")->isVisible());
        QCOMPARE(QApplication::focusWidget(), process);
        auto *mode = field<QComboBox>("filterMode");
        mode->setFocus();
        for (int i = 0; i < mode->findData("notch"); ++i)
            QTest::keyClick(mode, Qt::Key_Down);
        QCOMPARE(mode->currentData().toString(), QString("notch"));
        QVERIFY(field<QDoubleSpinBox>("notchFrequency")->isVisible());
        QVERIFY(!field<QComboBox>("tapCount")->isVisible());
        QCOMPARE(QApplication::focusWidget(), mode);

        canvas->setFocus();
        auto *channels = field<QDoubleSpinBox>("channels");
        scroll->ensureWidgetVisible(channels);
        const auto value = channels->value();
        const QPoint center = channels->rect().center();
        QWheelEvent wheel(center, channels->mapToGlobal(center), {}, {0, -120}, Qt::NoButton, Qt::NoModifier,
                          Qt::NoScrollPhase, false);
        QApplication::sendEvent(channels, &wheel);
        QCOMPARE(channels->value(), value);
        checkInspector();
    }

    void cameraSections()
    {
        add("openmv", true);
        auto sections = window->findChildren<QToolButton *>("openMvSection");
        QVERIFY(sections.size() >= 2);
        auto *section = sections.at(1);
        QVERIFY(!section->isChecked() && !window->findChild<QComboBox *>("exposure"));
        scroll->ensureWidgetVisible(section);
        QTest::mouseClick(section, Qt::LeftButton);
        auto *exposure = field<QComboBox>("exposure");
        QVERIFY(exposure->isVisible());
        exposure->setFocus();
        QTest::keyClick(exposure, Qt::Key_Down);
        QTRY_VERIFY(field<QDoubleSpinBox>("exposureUs")->isVisible());
        auto *source = field<QComboBox>("source");
        source->setFocus();
        QTest::keyClick(source, Qt::Key_Down);
        QVERIFY(!section->isVisible() && !exposure->isVisible());
        QTest::keyClick(source, Qt::Key_Up);
        QTRY_VERIFY(field<QDoubleSpinBox>("exposureUs")->isVisible());
        checkInspector();
    }

    void serialDraft()
    {
        add("serial");
        const auto first = canvas->selectedNode();
        auto *toggle = field<QPushButton>("serialToggle");
        QVERIFY(!toggle->isEnabled());
        auto *port = field<QComboBox>("serialPortSelector")->lineEdit();
        QTest::keyClicks(port, "test-port");
        QVERIFY(toggle->isEnabled());
        auto *input = field<QPlainTextEdit>("serialInput");
        input->setFocus();
        QTest::keyClicks(input, "AA 55");
        QVERIFY(!field<QPushButton>("serialSendButton")->isEnabled());
        add("serial", true);
        QVERIFY(field<QPlainTextEdit>("serialInput")->toPlainText().isEmpty());
        canvas->selectNode(first);
        QCOMPARE(field<QPlainTextEdit>("serialInput")->toPlainText(), QString("AA 55"));
        QVERIFY(!field<QPushButton>("serialSendButton")->isEnabled());
    }

    void webApiRoutes()
    {
        add("webapi");
        auto *library = field<QListWidget>("moduleLibrary");
        auto *item = library->findItems(moduleDefinition("webapi")->name, Qt::MatchExactly).value(0);
        QVERIFY(item);
        QVERIFY(!item->flags().testFlag(Qt::ItemIsEnabled));
        bool validated = false;
        QTimer::singleShot(0, window.get(), [&] {
            auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
            QVERIFY(dialog);
            auto *table = field<QTableWidget>("webApiRoutes");
            auto *save = dialog->findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Save);
            auto *append = field<QPushButton>("addWebApiRoute");
            for (int i = 0; i < 2; ++i) {
                QTest::mouseClick(append, Qt::LeftButton);
                QLineEdit *line = nullptr;
                if (!QTest::qWaitFor([&] {
                        line = qobject_cast<QLineEdit *>(QApplication::focusWidget());
                        return line && table->isAncestorOf(line);
                    }, 1000)) {
                    dialog->reject();
                    QFAIL("New route has no editor focus");
                }
                QTest::keyClicks(line, "camera/preview");
                QTest::keyClick(line, Qt::Key_Return);
                if (!QTest::qWaitFor([&] { return table->item(i, 0)->text() == "camera/preview"; }, 1000)) {
                    dialog->reject();
                    QFAIL("Return did not commit the route name");
                }
            }
            QTest::mouseClick(save, Qt::LeftButton);
            if (!dialog->isVisible())
                return;
            const bool rejected = field<QLabel>("routeError")->isVisible();
            auto *direction = table->cellWidget(0, 1);
            direction->setFocus();
            QTest::keyClick(direction, Qt::Key_Up);
            validated = rejected && table->currentRow() == 0;
            QTest::mouseClick(save, Qt::LeftButton);
            if (dialog->isVisible())
                dialog->reject();
        });
        QTest::mouseClick(field<QPushButton>("webApiEditRoutes"), Qt::LeftButton);
        QVERIFY(validated);
        QTRY_VERIFY(field<QPushButton>("webApiEditRoutes")->text().contains('2'));
        canvas->removeSelection();
        QVERIFY(item->flags().testFlag(Qt::ItemIsEnabled));
    }

    void templateDraft()
    {
        QTemporaryDir dir;
        const QString path = dir.filePath("测试.fhgraph");
        Graph project;
        const auto id = project.addNode("text", {});
        QString error;
        QVERIFY(dir.isValid() && project.save(path, error));
        window->openProject(path);
        canvas->selectNode(id);
        auto *editor = field<QPlainTextEdit>("textTemplateInput");
        editor->setFocus();
        editor->selectAll();
        QTest::keyClicks(editor, "edited");
        QVERIFY(window->isWindowModified());
        canvas->scene()->clearSelection();
        bool returned = false;
        QTimer respond;
        respond.setSingleShot(true);
        connect(&respond, &QTimer::timeout, [&] {
            if (auto *dialog = qobject_cast<QMessageBox *>(QApplication::activeModalWidget())) {
                returned = dialog->buttonRole(dialog->defaultButton()) == QMessageBox::RejectRole;
                QTest::keyClick(dialog, Qt::Key_Return);
            }
        });
        respond.start(0);
        window->openProject(path);
        QVERIFY(returned);
        QCOMPARE(canvas->selectedNode(), id);
        editor = field<QPlainTextEdit>("textTemplateInput");
        QCOMPARE(editor->toPlainText(), QString("edited"));
        QCOMPARE(window->focusWidget(), editor);
        // The offscreen platform deactivates all windows after a modal closes.
        window->activateWindow();
        QTRY_VERIFY(editor->hasFocus());
        QTest::keyClick(editor, Qt::Key_Return, Qt::ControlModifier);
        QTest::keySequence(editor, QKeySequence::Save);
        QTRY_VERIFY(!window->isWindowModified());
        window->openProject(path);
        canvas->selectNode(id);
        QCOMPARE(field<QPlainTextEdit>("textTemplateInput")->toPlainText(), QString("edited"));
        // Opening the same file after choosing Save must use the newly written version.
        add("scope");
        QTimer::singleShot(0, window.get(), [] {
            if (auto *dialog = qobject_cast<QMessageBox *>(QApplication::activeModalWidget()))
                dialog->defaultButton()->click();
        });
        window->openProject(path);
        QCOMPARE(canvas->scene()->items().size(), 2);
        QVERIFY(Graph::load(path, project, error));
        QCOMPARE(project.nodes().size(), 2);
    }
};

int main(int argc, char **argv)
{
    QTemporaryDir settings;
    if (!settings.isValid())
        return 1;
    QApplication app(argc, argv);
    app.setOrganizationName("FantasyHostTests");
    app.setApplicationName("WindowTests");
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, settings.path());
    WindowTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "window.moc"
