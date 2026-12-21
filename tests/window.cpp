#include "window.h"
#include "canvas.h"

#include <QAction>
#include <QApplication>
#include <QComboBox>
#include <QContextMenuEvent>
#include <QDialogButtonBox>
#include <QDockWidget>
#include <QDoubleSpinBox>
#include <QGraphicsItem>
#include <QLineEdit>
#include <QLabel>
#include <QListWidget>
#include <QMenu>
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

    void drag(QPointF from, QPointF to)
    {
        QWidget *view = canvas->viewport();
        QTest::mousePress(view, Qt::LeftButton, {}, canvas->mapFromScene(from));
        QTest::mouseMove(view, canvas->mapFromScene((from + to) / 2));
        QTest::mouseMove(view, canvas->mapFromScene(to));
        QTest::mouseRelease(view, Qt::LeftButton, {}, canvas->mapFromScene(to));
    }

    bool chooseCanvasAction(QPointF point, const QString &label)
    {
        bool clicked = false;
        QTimer respond;
        respond.setSingleShot(true);
        connect(&respond, &QTimer::timeout, [&] {
            auto *menu = canvas->findChild<QMenu *>();
            if (!menu)
                return;
            for (auto *action : menu->actions()) {
                if (action->text() == label) {
                    QTest::mouseClick(menu, Qt::LeftButton, {}, menu->actionGeometry(action).center());
                    clicked = true;
                    break;
                }
            }
            menu->close();
        });
        respond.start(0);
        const auto pos = canvas->mapFromScene(point);
        QContextMenuEvent event(QContextMenuEvent::Mouse, pos, canvas->viewport()->mapToGlobal(pos));
        QApplication::sendEvent(canvas->viewport(), &event);
        return clicked;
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

    void projectHistory()
    {
        QTemporaryDir dir;
        const QString path = dir.filePath("history.fhgraph");
        QString error;
        QVERIFY(dir.isValid() && Graph().save(path, error));
        window->openProject(path);
        auto *undo = field<QAction>("undo");
        auto *redo = field<QAction>("redo");
        QVERIFY(!undo->isEnabled() && !redo->isEnabled());
        add("serial");
        add("scope");
        QTest::keySequence(canvas, QKeySequence::Save);
        QVERIFY(!window->isWindowModified() && undo->isEnabled());

        QTest::keyClick(canvas, Qt::Key_Z, Qt::ControlModifier);
        QCOMPARE(canvas->scene()->items().size(), 1);
        QVERIFY(window->isWindowModified() && redo->isEnabled());
        undo->trigger();
        QVERIFY(canvas->scene()->items().isEmpty() && !undo->isEnabled());
        QTest::keyClick(canvas, Qt::Key_Z, Qt::ControlModifier | Qt::ShiftModifier);
        QCOMPARE(canvas->scene()->items().size(), 1);
#ifdef Q_OS_WIN
        QTest::keyClick(canvas, Qt::Key_Y, Qt::ControlModifier);
#else
        redo->trigger();
#endif
        QCOMPARE(canvas->scene()->items().size(), 2);
        QVERIFY(!window->isWindowModified() && !redo->isEnabled());

        // A new branch at the same depth as the saved project must still be dirty.
        undo->trigger();
        add("filter");
        QVERIFY(window->isWindowModified() && !redo->isEnabled());
        QTest::keySequence(canvas, QKeySequence::Save);
        QVERIFY(!window->isWindowModified());
        window->openProject(path);
        QVERIFY(!undo->isEnabled() && !redo->isEnabled());
    }

    void undoChannelChange()
    {
        QTemporaryDir dir;
        const QString path = dir.filePath("scope.fhgraph");
        Graph project;
        const auto serial = project.addNode("serial", {});
        const auto scope = project.addNode("scope", {400, 0});
        QVERIFY(project.setParameter(scope, "channels", 2));
        QVERIFY(project.setParameter(scope, "triggerChannel", 2));
        QString error;
        QVERIFY(!project.connect({serial, "out"}, {scope, "ch2"}, nullptr, error).isNull());
        QVERIFY(dir.isValid() && project.save(path, error));
        window->openProject(path);
        canvas->selectNode(scope);
        field<QDoubleSpinBox>("channels")->stepDown();
        QCOMPARE(canvas->scene()->items().size(), 2);
        QCOMPARE(field<QDoubleSpinBox>("triggerChannel")->value(), 1.0);

        field<QAction>("undo")->trigger();
        QCOMPARE(canvas->scene()->items().size(), 3);
        QCOMPARE(canvas->selectedNode(), scope);
        QCOMPARE(field<QDoubleSpinBox>("channels")->value(), 2.0);
        QCOMPARE(field<QDoubleSpinBox>("triggerChannel")->value(), 2.0);
        QVERIFY(!window->isWindowModified());
        field<QAction>("redo")->trigger();
        QCOMPARE(canvas->scene()->items().size(), 2);
        QCOMPARE(field<QDoubleSpinBox>("channels")->value(), 1.0);
        QVERIFY(window->isWindowModified());
    }

    void undoGestures()
    {
        window->resize(1260, 740);
        add("scope");
        const auto id = canvas->selectedNode();
        canvas->setScopePaused(id, true);
        auto *card = canvas->scene()->selectedItems().first();
        const QPointF start = card->pos();
        const QSizeF size = card->boundingRect().size();
        const QPointF grip = card->sceneBoundingRect().bottomRight() - QPointF(22, 17);
        drag(grip, grip + QPointF(40, 24));
        const auto resized = card->boundingRect().size();
        QVERIFY(resized.width() > size.width());
        drag(start + QPointF(50, 20), start + QPointF(100, 54));
        const auto moved = card->pos();
        QVERIFY(moved != start);

        auto *undo = field<QAction>("undo");
        auto *redo = field<QAction>("redo");
        undo->trigger();
        QCOMPARE(card->pos(), start);
        QCOMPARE(card->boundingRect().size(), resized);
        undo->trigger();
        QCOMPARE(card->boundingRect().size(), size);
        redo->trigger();
        redo->trigger();
        QCOMPARE(card->pos(), moved);
        QCOMPARE(card->boundingRect().size(), resized);
        QVERIFY(canvas->scopePaused(id));
    }

    void lockPositions()
    {
        window->resize(1260, 740);
        add("serial");
        auto *first = canvas->scene()->selectedItems().first();
        add("serial");
        auto *second = canvas->scene()->selectedItems().first();
        const auto a = first->pos();
        const auto b = second->pos();
        const QPointF header(55, 20);
        const QPointF delta(25, 30);
        QVERIFY(chooseCanvasAction(a + header, "固定位置"));
        drag(a + header, a + header + delta);
        QCOMPARE(first->pos(), a);
        QVERIFY(first->isSelected());
        auto *undo = field<QAction>("undo");
        undo->trigger();
        QVERIFY(first->flags().testFlag(QGraphicsItem::ItemIsMovable));
        field<QAction>("redo")->trigger();
        second->setSelected(true);
        drag(b + header, b + header + delta);
        QCOMPARE(first->pos(), a);
        QVERIFY(second->pos() != b);
        undo->trigger();
        QCOMPARE(second->pos(), b);
        QVERIFY(chooseCanvasAction(b + header, "固定位置"));
        QVERIFY(!second->flags().testFlag(QGraphicsItem::ItemIsMovable));
        QVERIFY(chooseCanvasAction(b + header, "解除固定"));
        QVERIFY(first->flags().testFlag(QGraphicsItem::ItemIsMovable));
        QVERIFY(second->flags().testFlag(QGraphicsItem::ItemIsMovable));
        undo->trigger();
        QVERIFY(!first->flags().testFlag(QGraphicsItem::ItemIsMovable));
        QVERIFY(!second->flags().testFlag(QGraphicsItem::ItemIsMovable));
    }

    void undoConnectedSelection()
    {
        QTemporaryDir dir;
        const QString path = dir.filePath("connected.fhgraph");
        Graph project;
        const auto source = project.addNode("serial", {});
        const auto sink = project.addNode("scope", {350, 0});
        QString error;
        QVERIFY(!project.connect({source, "out"}, {sink, "ch1"}, nullptr, error).isNull());
        QVERIFY(dir.isValid() && project.save(path, error));
        window->openProject(path);
        for (auto *item : canvas->scene()->items())
            item->setSelected(true);
        canvas->copySelection();
        canvas->pasteClipboard({0, 360});
        QCOMPARE(canvas->scene()->items().size(), 6);
        auto *undo = field<QAction>("undo");
        auto *redo = field<QAction>("redo");
        undo->trigger();
        QCOMPARE(canvas->scene()->items().size(), 3);
        QVERIFY(!window->isWindowModified());
        redo->trigger();
        QCOMPARE(canvas->scene()->selectedItems().size(), 2);
        QTest::keyClick(canvas, Qt::Key_Delete);
        QCOMPARE(canvas->scene()->items().size(), 3);
        undo->trigger();
        QCOMPARE(canvas->scene()->items().size(), 6);
        redo->trigger();
        QTest::keySequence(canvas, QKeySequence::Save);
        Graph saved;
        QVERIFY(Graph::load(path, saved, error));
        QVERIFY(saved == project);
    }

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
        port->setFocus();
        QTest::keyClicks(port, "test-port");
        QVERIFY(toggle->isEnabled());
        canvas->setFocus();
        QTest::keySequence(canvas, QKeySequence::Undo);
        QCOMPARE(canvas->selectedNode(), first);
        QVERIFY(field<QComboBox>("serialPortSelector")->currentText().isEmpty());
        QTest::keySequence(canvas, QKeySequence::Redo);
        QCOMPARE(field<QComboBox>("serialPortSelector")->currentText(), QString("test-port"));
        auto *input = field<QPlainTextEdit>("serialInput");
        input->setFocus();
        QTest::keyClicks(input, "AA");
        QTest::keySequence(input, QKeySequence::Undo);
        QCOMPARE(window->focusWidget(), input);
        QVERIFY(input->toPlainText().isEmpty());
        QTest::keySequence(input, QKeySequence::Redo);
        QCOMPARE(input->toPlainText(), QString("AA"));
        QTest::keyClicks(input, " 55");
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
        field<QAction>("undo")->trigger();
        QVERIFY(!item->flags().testFlag(Qt::ItemIsEnabled));
        QVERIFY(field<QPushButton>("webApiEditRoutes")->text().contains('2'));
        field<QAction>("redo")->trigger();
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
        canvas->removeSelection();
        field<QAction>("undo")->trigger();
        QCOMPARE(field<QPlainTextEdit>("textTemplateInput")->toPlainText(), QString("edited"));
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
