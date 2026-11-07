#include "Player.h"

Player::Player(QWidget *parent) : QMainWindow(parent)
{
    ui.setupUi(this);
    InitUI();

    connect(ui.btnClose, &QPushButton::clicked, this, &Player::close); // 关联标题栏按钮到窗体槽函数
    connect(ui.btnMin, &QPushButton::clicked, this, &Player::showMinimized);
    connect(ui.btnMax, &QPushButton::clicked, this, &Player::OnMaxBtnClickd);
    connect(ui.btnOpen, &QPushButton::clicked, this, &Player::OnOpenBtnClickd); // 构造函数中连接点击事件
    connect(ui.btnAddFile, &QPushButton::clicked, this, &Player::OnOpenBtnClickd); // 构造函数中连接点击事件
    connect(ui.btnDrawer, &QPushButton::clicked, this, &Player::OnDrawerBtnClickd);
    connect(ui.btnListAdd, &QPushButton::clicked, this, &Player::OnOpenFolderClicker);
}

Player::~Player()
{

}

void Player::InitUI() {
    ui.widgetPlaylist->hide();
    setWindowFlags(Qt::FramelessWindowHint | Qt::WindowMinMaxButtonsHint); // 去掉原生边框

    QPixmap pix(":/IQIYI_Player/Icons/folder.png");
    QSize targetSize(400, 320);
    QPixmap scaledPix = pix.scaled(targetSize, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    ui.lblIllustration->setPixmap(scaledPix);

    ui.treeWidgetPlaylist->header()->setSectionResizeMode(0, QHeaderView::Stretch);
    ui.treeWidgetPlaylist->header()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    ui.treeWidgetPlaylist->header()->resizeSection(1, 60);
    ui.treeWidgetPlaylist->setSelectionBehavior(QAbstractItemView::SelectRows);
    ui.treeWidgetPlaylist->setIndentation(18);
    ui.treeWidgetPlaylist->setFocusPolicy(Qt::NoFocus);
}

void Player::AddFolderToPlaylist(QString& folderPath) {
    if (folderPath.isEmpty()) return;

    QDir dir(folderPath);
    if (!dir.exists()) return;

    QStringList nameFilters;
    nameFilters << "*.mp4" << "*.mkv" << "*.avi" << "*.flv"
                << "*.mov" << "*.ts" << "*.mp3" << "*.wav"
                << "*.jpg" << "*.png" << "*.jpeg";

    QFileInfoList fileList = dir.entryInfoList(nameFilters, QDir::Files, QDir::Name);
    if (fileList.isEmpty()) {
        qDebug() << "该文件夹下没有可播放的媒体文件:" << folderPath;
        return;
    }

    QTreeWidgetItem* folderItem = new QTreeWidgetItem();
    folderItem->setText(0, dir.dirName());

    folderItem->setText(1, QString("共%1个").arg(fileList.size()));
    folderItem->setTextAlignment(1, Qt::AlignRight | Qt::AlignVCenter);
    folderItem->setForeground(1, QBrush(QColor("#687c73")));

    for (const QFileInfo& fileInfo : fileList) {
        QTreeWidgetItem* childItem = new QTreeWidgetItem();

        childItem->setText(0, fileInfo.fileName());
        childItem->setText(1, "--:--");
        childItem->setTextAlignment(1, Qt::AlignRight | Qt::AlignVCenter);
        childItem->setForeground(1, QBrush(QColor("#687c73")));
        childItem->setData(0, Qt::UserRole, fileInfo.absoluteFilePath());

        folderItem->addChild(childItem);
    }

    ui.treeWidgetPlaylist->addTopLevelItem(folderItem);
    folderItem->setExpanded(true);
    ui.stackedWidget_2->setCurrentIndex(1);
}

void Player::mousePressEvent(QMouseEvent* event) { // 实现拖动标题栏移动窗口
    if (event->button() == Qt::LeftButton) {
        m_dragPos = event->globalPosition().toPoint() - frameGeometry().topLeft();
        event->accept();
    }
}

void Player::mouseMoveEvent(QMouseEvent* event) {
    if (event->buttons() & Qt::LeftButton) {
        move(event->globalPosition().toPoint() - m_dragPos);
        event->accept();
    }
}

void Player::OnMaxBtnClickd() {
    if (isMaximized()) {
        showNormal();
    }
    else {
        showMaximized();
    }
}

void Player::OnOpenBtnClickd() {
    QString filePath = QFileDialog::getOpenFileName(
        this, "选择图片", "", "图片文件 (*.jpg *.jpeg *.png *.bmp *.webp)"
    );
    if (filePath.isEmpty()) return;

    // 1. 调用独立解码模块解码图片
    ImageFrame frame = ImageDecoder::decode(filePath);
    if (!frame.isValid) {
        QMessageBox::warning(this, "错误", "FFmpeg 解码失败！");
        return;
    }

    // 2. 切走欢迎页，显示 OpenGL 渲染页
    ui.stackedWidget->setCurrentIndex(1); // 切到第2页（OpenGL 所在页）

    // 3. 将解码出的数据喂给 OpenGL 进行着色器渲染！
    ui.openGLWidget->renderFrame(frame.rgbData, frame.width, frame.height);
}

void Player::OnDrawerBtnClickd() {
    // 1. 获取当前显示状态并取反切换
    bool isVisible = ui.widgetPlaylist->isVisible();
    ui.widgetPlaylist->setVisible(!isVisible);

    // 3. 动态切换 SVG 图标
    if (!isVisible) {
        // 展开状态：箭头朝右 〉（提示点击可向右收回）
        ui.btnDrawer->setIcon(QIcon(":/IQIYI_Player/Icons/drawer_right.svg"));
    }
    else {
        // 收起状态：箭头朝左 〈（提示点击可向左展开）
        ui.btnDrawer->setIcon(QIcon(":/IQIYI_Player/Icons/drawer_left.svg"));
    }
}

void Player::OnOpenFolderClicker() {
    QString folderPath = QFileDialog::getExistingDirectory(this, "选择包含媒体文件的文件夹", QString(), 
                         QFileDialog::ShowDirsOnly | QFileDialog::DontResolveSymlinks);

    if (!folderPath.isEmpty()) {
        AddFolderToPlaylist(folderPath);
    }
}
