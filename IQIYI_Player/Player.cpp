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