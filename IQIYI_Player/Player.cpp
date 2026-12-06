#include "Player.h"
#include "../ImageDecoder/ImageDecoder.h"
#include "../AudioDecoder/AudioDecoder.h"
#include "../VideoDecoder/VideoDecoder.h"
#include "../NDIManager/NDIManager.h"

Player::Player(QWidget* parent) : QMainWindow(parent)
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
    connect(ui.sliderProgress, &PlayerSlider::sigProgressSeek, this, &Player::OnProgressSeek); // 监听用户点击进度条事件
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

    // 在 Player 构造函数 / InitUI() 中初始化
    m_ndiManager = new NDIManager(this);
    m_ndiManager->startSend("IQIYI_Player_Live");

    // 1. 初始化播放器
    m_audioDecoder = new AudioDecoder(this);

    connect(m_audioDecoder, &AudioDecoder::frameReady, this, [this](const AudioFrame& frame) {
        // 如果开启了 NDI 推流，顺便将声音推送到局域网！
        m_ndiManager->sendAudioFrame(frame.pcmData.data(), (int)frame.pcmData.size(), frame.sampleRate, frame.channels);
        });

    // 2. 双击播放列表里的文件（无论是 MP3 还是带有音频的 MP4 视频）
    connect(ui.treeWidgetPlaylist, &QTreeWidget::itemDoubleClicked, this, [this](QTreeWidgetItem* item, int column) {
        QString filePath = item->data(0, Qt::UserRole).toString();
        if (!filePath.isEmpty()) {
            OnPlayMediaFile(filePath);
        }
        });

    m_videoDecoder = new VideoDecoder(this);

    // 【新增】接收视频总时长信号，初始化进度条最大值与剩余时间初值
    connect(m_videoDecoder, &VideoDecoder::sigDurationChanged, this, [this](double totalSec) {
        m_totalDurationSec = totalSec;
        ui.sliderProgress->setRange(0, static_cast<int>(totalSec));
        ui.lblTime->setText(formatRemainingTime(0.0, m_totalDurationSec));
    });

    // 核心信号槽：VideoDecoder 解出一帧，送 OpenGL 绘制，并实时刷新剩余时间与进度条
    connect(m_videoDecoder, &VideoDecoder::frameReady, this, [this](const VideoFrame& frame) {
        // 1. 渲染画面
        ui.openGLWidget->renderFrame(frame.rgbData, frame.width, frame.height);

        // 2. 刷新倒计时剩余时间
        ui.lblTime->setText(formatRemainingTime(frame.pts, m_totalDurationSec));

        // 3. 用户未拖拽进度条时，正常推进滑块位置
        if (!ui.sliderProgress->isSliderDown()) {
            ui.sliderProgress->setValue(static_cast<int>(frame.pts));
        }

        // 4. 如果开启了 NDI 推流，顺便将画面推送到局域网！
        m_ndiManager->sendVideoFrame(frame.rgbData.data(), frame.width, frame.height);
    });

    // ==================== 【场景二：NDI 拉流（接收局域网其他电脑的画面和声音）】 ====================
    /*
    connect(m_ndiManager, &NDIManager::sigVideoReceived, this, [this](std::vector<uint8_t> rgb24, int w, int h) {
        // 直接使用之前预留好的推流接口，驱动 OpenGL 上屏！
        m_videoDecoder->pushRgbData(rgb24.data(), (int)rgb24.size(), w, h);
     });

    connect(m_ndiManager, &NDIManager::sigAudioReceived, this, [this](std::vector<uint8_t> pcm16, int sampleRate, int channels) {
        // 确保第一次收到音频或采样率变化时打开匹配采样率（如 48000Hz）的声卡
        static int currentRate = 0;
        if (currentRate != sampleRate) {
            m_audioDecoder->startExternalAudio(sampleRate, channels);
            currentRate = sampleRate;
        }
        // 直接使用之前预留好的推流接口，驱动 SDL 扬声器发声！
        m_audioDecoder->pushPcmData(pcm16.data(), (int)pcm16.size());
    });
    */
}

// 【新增】只计算并格式化剩余时间函数
QString Player::formatRemainingTime(double currentSec, double totalSec) {
    if (totalSec <= 0.0) {
        return "-00:00";
    }

    double remaining = totalSec - currentSec;
    if (remaining < 0.0) remaining = 0.0;

    int totalSeconds = static_cast<int>(remaining);
    int minutes = totalSeconds / 60;
    int seconds = totalSeconds % 60;
    int hours = minutes / 60;

    if (hours > 0) {
        minutes = minutes % 60;
        return QString("-%1:%2:%3")
            .arg(hours, 2, 10, QChar('0'))
            .arg(minutes, 2, 10, QChar('0'))
            .arg(seconds, 2, 10, QChar('0'));
    }
    else {
        return QString("-%1:%2")
            .arg(minutes, 2, 10, QChar('0'))
            .arg(seconds, 2, 10, QChar('0'));
    }
}

void Player::AddFolderToPlaylist(const QString& folderPath) {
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

void Player::OnPlayMediaFile(const QString& filePath) {
    if (filePath.isEmpty()) return;

    // 1. 切换到第 1 页（OpenGL 视频黑屏区）
    ui.stackedWidget->setCurrentIndex(1);

    // 2. 将底部的播放按钮图标切为暂停图标（⏸）
    // ui.btnPlay->setIcon(...);

    // 3. 同时启动音频播放与视频播放！
    m_audioDecoder->playFile(filePath);
    m_videoDecoder->playFile(filePath);

    qDebug() << "正在播放音视频:" << filePath;
}

void Player::OnProgressSeek(int targetSec) {
    double sec = (double)targetSec;

    // 1. 音频跳转
    if (m_audioDecoder) {
        m_audioDecoder->seek(sec);
    }

    // 2. 视频同时跳转
    if (m_videoDecoder) {
        m_videoDecoder->seek(sec);
    }

    // 【新增】Seek 触发瞬间立刻刷新剩余时间，避免界面显示卡顿
    ui.lblTime->setText(formatRemainingTime(sec, m_totalDurationSec));

    qDebug() << "音视频同时跳转到:" << sec << "秒";
}