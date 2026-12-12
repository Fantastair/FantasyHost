#include "webapi.h"
#include "webapicodec.h"
#include "window.h"

#include <QApplication>
#include <QClipboard>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QHeaderView>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSpinBox>
#include <QStatusBar>
#include <QTableWidget>
#include <QVBoxLayout>

namespace {
std::optional<QJsonArray> editApiRoutes(QWidget *parent, const QJsonValue &current)
{
    QDialog dialog(parent);
    dialog.setWindowTitle("Web API 接口");
    dialog.resize(760, 430);
    auto *layout = new QVBoxLayout(&dialog);
    auto *guidance = new QLabel("路径填相对名称，例如 camera/preview。输入使用 POST /api/v1/in/，输出使用 GET /api/v1/out/。", &dialog);
    guidance->setWordWrap(true);
    layout->addWidget(guidance);

    auto *table = new QTableWidget(0, 4, &dialog);
    table->setObjectName("webApiRoutes");
    table->setHorizontalHeaderLabels({"路径名称", "方向", "数据格式", "用途说明"});
    table->horizontalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
    table->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Interactive);
    table->horizontalHeader()->setSectionResizeMode(3, QHeaderView::Stretch);
    table->setColumnWidth(0, 164);
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    table->setSelectionMode(QAbstractItemView::SingleSelection);
    table->verticalHeader()->hide();
    layout->addWidget(table, 1);

    auto *actions = new QHBoxLayout;
    auto *add = new QPushButton("添加接口", &dialog);
    auto *remove = new QPushButton("删除选中接口", &dialog);
    actions->addWidget(add);
    actions->addWidget(remove);
    actions->addStretch();
    layout->addLayout(actions);
    auto *error = new QLabel(&dialog);
    error->setWordWrap(true);
    error->setAccessibleName("接口配置错误");
    layout->addWidget(error);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel, &dialog);
    buttons->button(QDialogButtonBox::Save)->setText("保存接口");
    buttons->button(QDialogButtonBox::Cancel)->setText("取消");
    layout->addWidget(buttons);

    const auto append = [table](const WebApiRoute &route) {
        const int row = table->rowCount();
        table->insertRow(row);
        auto *name = new QTableWidgetItem(route.name);
        name->setData(Qt::UserRole, route.id);
        table->setItem(row, 0, name);
        auto *direction = new QComboBox(table);
        direction->addItem("输入（POST）");
        direction->addItem("输出（GET）");
        direction->setCurrentIndex(route.direction == WebApiDirection::Input ? 0 : 1);
        table->setCellWidget(row, 1, direction);
        auto *format = new QComboBox(table);
        for (const auto &entry : webApiFormats())
            format->addItem(entry.label, entry.id);
        format->setCurrentIndex(format->findData(route.format));
        table->setCellWidget(row, 2, format);
        table->setItem(row, 3, new QTableWidgetItem(route.description));
    };
    const auto refreshActions = [=] {
        add->setEnabled(table->rowCount() < maxWebApiRoutes);
        remove->setEnabled(table->currentRow() >= 0);
    };
    for (const auto &route : apiRoutes(current))
        append(route);
    refreshActions();
    QObject::connect(table, &QTableWidget::currentCellChanged, &dialog, refreshActions);
    QObject::connect(add, &QPushButton::clicked, &dialog, [=] {
        append({QUuid::createUuid().toString(QUuid::WithoutBraces), {}, {}, "text", WebApiDirection::Output});
        table->setCurrentCell(table->rowCount() - 1, 0);
        table->editItem(table->currentItem());
        refreshActions();
    });
    QObject::connect(remove, &QPushButton::clicked, &dialog, [=] {
        if (table->currentRow() >= 0)
            table->removeRow(table->currentRow());
        refreshActions();
    });
    std::optional<QJsonArray> result;
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, [&] {
        QJsonArray value;
        for (int row = 0; row < table->rowCount(); ++row) {
            const auto *name = table->item(row, 0);
            const auto *direction = qobject_cast<QComboBox *>(table->cellWidget(row, 1));
            const auto *format = qobject_cast<QComboBox *>(table->cellWidget(row, 2));
            const WebApiRoute route{name->data(Qt::UserRole).toString(), name->text().trimmed(),
                                    table->item(row, 3)->text(), format->currentData().toString(),
                                    direction->currentIndex() == 0 ? WebApiDirection::Input : WebApiDirection::Output};
            value.append(route.toJson());
        }
        const QString problem = validateWebApiRoutes(value);
        if (!problem.isEmpty()) {
            error->setText(problem);
            return;
        }
        result = std::move(value);
        dialog.accept();
    });
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    dialog.exec();
    return result;
}
}

void MainWindow::createWebApiControls(QWidget *pane, const Node &node)
{
    const QUuid id = node.id;
    auto *module = runner.webApi(id);
    const QString address = module ? module->baseUrl() : QString{};
    const bool running = !address.isEmpty();

    auto *formWidget = new QWidget(pane);
    auto *form = new QFormLayout(formWidget);
    form->setContentsMargins(0, 0, 0, 0);
    form->setRowWrapPolicy(QFormLayout::WrapLongRows);
    auto *port = new QSpinBox(formWidget);
    port->setObjectName("webApiListenPort");
    port->setRange(0, 65535);
    port->setSpecialValueText("自动分配");
    port->setValue(node.parameters.value(webApiListenPort).toInt());
    port->setEnabled(!running);
    form->addRow("监听端口", port);
    connect(port, &QSpinBox::valueChanged, this, [this, id](int value) {
        setParameter(id, webApiListenPort, value);
    });
    if (running) {
        auto *listUrl = new QLineEdit(address + "/api/v1/list", formWidget);
        listUrl->setObjectName("webApiListUrl");
        listUrl->setReadOnly(true);
        form->addRow("接口目录", listUrl);
    }
    inspectorLayout->addWidget(formWidget);

    auto *toggle = new QPushButton(running ? "停止本地服务" : "启动本地服务", pane);
    toggle->setObjectName("webApiToggle");
    inspectorLayout->addWidget(toggle);
    connect(toggle, &QPushButton::clicked, this, [this, id] {
        auto *api = runner.webApi(id);
        if (!api)
            return;
        if (!api->baseUrl().isEmpty()) {
            api->close();
        } else {
            QString error;
            if (!api->start(error)) {
                statusBar()->showMessage(error, 8500);
                return;
            }
        }
        statusBar()->clearMessage();
        QTimer::singleShot(0, this, [this, id] { if (inspectedNode == id) refreshInspector(); });
    });
    if (running) {
        auto *copy = new QPushButton("复制 Bearer 令牌", pane);
        copy->setObjectName("webApiCopyToken");
        inspectorLayout->addWidget(copy);
        connect(copy, &QPushButton::clicked, this, [this, id] {
            if (auto *api = runner.webApi(id)) {
                QApplication::clipboard()->setText(api->token());
                statusBar()->showMessage("已复制 Web API 令牌", 3500);
            }
        });
    }

    const auto routes = node.parameters.value(webApiRoutes);
    auto *edit = new QPushButton(QString("配置接口（%1）").arg(routes.toArray().size()), pane);
    edit->setObjectName("webApiEditRoutes");
    inspectorLayout->addWidget(edit);
    connect(edit, &QPushButton::clicked, this, [this, id] {
        const Node *current = graph.node(id);
        if (!current)
            return;
        if (auto routes = editApiRoutes(this, current->parameters.value(webApiRoutes))) {
            setParameter(id, webApiRoutes, *routes);
            QTimer::singleShot(0, this, [this, id] { if (inspectedNode == id) refreshInspector(); });
        }
    });
}
