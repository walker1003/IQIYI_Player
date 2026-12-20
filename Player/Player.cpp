#include "Player.h"
#include "ImageProcessor/ImageProcessor.h"
#include "AudioProcessor/AudioProcessor.h"
#include "VideoProcessor/VideoProcessor.h"
#include "NDIManager/NDIManager.h"

Player::Player(QWidget* parent) : QMainWindow(parent)
{
    ui.setupUi(this);
    InitUI();

    connect(ui.btnPin, &QPushButton::clicked, this, &Player::OnPinBtnClicked);
    connect(ui.btnMin, &QPushButton::clicked, this, &Player::OnMinBtnClicked);
    connect(ui.btnMax, &QPushButton::clicked, this, &Player::OnMaxBtnClicked);
    connect(ui.btnClose, &QPushButton::clicked, this, &Player::OnCloseBtnClicked);          

    connect(ui.btnOpen, &QPushButton::clicked, this, &Player::OnOpenBtnClickd);
    connect(ui.btnAddFile, &QPushButton::clicked, this, &Player::OnOpenBtnClickd);
    connect(ui.btnDrawer, &QPushButton::clicked, this, &Player::OnDrawerBtnClickd);

    connect(ui.btnListAdd, &QPushButton::clicked, this, &Player::OnOpenFolderClicker);
    connect(ui.sliderProgress, &PlayerSlider::sigProgressSeek, this, &Player::OnProgressSeek);                          // 监听用户点击进度条事件
}

Player::~Player() {

}

void Player::InitUI() {
    ui.widgetPlaylist->hide();
    setWindowFlags(Qt::FramelessWindowHint | Qt::WindowMinMaxButtonsHint);                                              // 去掉原生边框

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

    m_ndiManager = new NDIManager(this);                                                                                // 在 Player 构造函数 / InitUI() 中初始化
    m_ndiManager->startSend("IQIYI_Player_Live");

    m_audioProcessor = new AudioProcessor(this);                                                                        // 初始化播放器
    connect(m_audioProcessor, &AudioProcessor::frameReady, this, [this](const AudioFrame& frame) {
        m_ndiManager->sendAudioFrame(frame.pcmData.data(), (int)frame.pcmData.size(), frame.sampleRate, frame.channels); // 如果开启了 NDI 推流，顺便将声音推送到局域网！
     });

    
    connect(ui.treeWidgetPlaylist, &QTreeWidget::itemDoubleClicked, this, [this](QTreeWidgetItem* item, int column) {   // 双击播放列表里的文件（无论是 MP3 还是带有音频的 MP4 视频）
        QString filePath = item->data(0, Qt::UserRole).toString();
        if (!filePath.isEmpty()) {
            OnPlayMediaFile(filePath);
        }
    });

    m_videoProcessor = new VideoProcessor(this);
    connect(m_videoProcessor, &VideoProcessor::sigDurationChanged, this, [this](double totalSec) {                      // 接收视频总时长信号，初始化进度条最大值与剩余时间初值
        m_totalDurationSec = totalSec;
        ui.sliderProgress->setRange(0, static_cast<int>(totalSec));
        ui.lblTime->setText(formatRemainingTime(0.0, m_totalDurationSec));
    });

    connect(m_videoProcessor, &VideoProcessor::frameReady, this, [this](const VideoFrame& frame) {                      // 核心信号槽：VideoProcessor 解出一帧，送 OpenGL 绘制，并实时刷新剩余时间与进度条
        ui.openGLWidget->renderFrame(frame.rgbData, frame.width, frame.height);                                         // 渲染画面
        ui.lblTime->setText(formatRemainingTime(frame.pts, m_totalDurationSec));                                        // 刷新倒计时剩余时间

        if (!ui.sliderProgress->isSliderDown()) {                                                                       // 用户未拖拽进度条时，正常推进滑块位置
            ui.sliderProgress->setValue(static_cast<int>(frame.pts));
        }

        m_ndiManager->sendVideoFrame(frame.rgbData.data(), frame.width, frame.height);                                  // 如果开启了 NDI 推流，将画面推送到局域网
    });
    
    /*
    // ==================== 【场景二：NDI 拉流（接收局域网其他电脑的画面和声音）】 ====================
    connect(m_ndiManager, &NDIManager::sigVideoReceived, this, [this](std::vector<uint8_t> rgb24, int w, int h) {
        // 直接使用之前预留好的推流接口，驱动 OpenGL 上屏！
        m_videoProcessor->pushRgbData(rgb24.data(), (int)rgb24.size(), w, h);
     });

    connect(m_ndiManager, &NDIManager::sigAudioReceived, this, [this](std::vector<uint8_t> pcm16, int sampleRate, int channels) {
        // 确保第一次收到音频或采样率变化时打开匹配采样率（如 48000Hz）的声卡
        static int currentRate = 0;
        if (currentRate != sampleRate) {
            m_audioProcessor->startExternalAudio(sampleRate, channels);
            currentRate = sampleRate;
        }
        // 直接使用之前预留好的推流接口，驱动 SDL 扬声器发声！
        m_audioProcessor->pushPcmData(pcm16.data(), (int)pcm16.size());
    });
    */
}


QString Player::formatRemainingTime(double currentSec, double totalSec) {                                               // 只计算并格式化剩余时间函数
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

void Player::mousePressEvent(QMouseEvent* event) {                                                                      // 实现拖动标题栏移动窗口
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

void Player::OnPinBtnClicked() {

}

void Player::OnMinBtnClicked() {
    showMinimized();
}

void Player::OnMaxBtnClicked() {
    if (isMaximized()) {
        showNormal();
    }
    else {
        showMaximized();
    }
}

void Player::OnCloseBtnClicked() {
    close();
}

void Player::OnOpenBtnClickd() {
    QString filePath = QFileDialog::getOpenFileName(
        this, "选择图片", "", "图片文件 (*.jpg *.jpeg *.png *.bmp *.webp)"
    );
    if (filePath.isEmpty()) return;

    ImageFrame frame = ImageProcessor::decode(filePath);                                                                // 调用独立解码模块解码图片
    if (!frame.valid) {
        QMessageBox::warning(this, "错误", "FFmpeg 解码失败！");
        return;
    }

    ui.stackedWidget->setCurrentIndex(1);                                                                               // 切走欢迎页，显示 OpenGL 渲染页
    ui.openGLWidget->renderFrame(frame.data, frame.width, frame.height);                                                // 将解码出的数据喂给 OpenGL 进行着色器渲染！
}

void Player::OnDrawerBtnClickd() {
    bool isVisible = ui.widgetPlaylist->isVisible();                                                                    // 获取当前显示状态并取反切换
    ui.widgetPlaylist->setVisible(!isVisible);

    if (!isVisible) {                                                                                                   // 动态切换 SVG 图标
        ui.btnDrawer->setIcon(QIcon(":/IQIYI_Player/Icons/drawer_right.svg"));
    }
    else {
        ui.btnDrawer->setIcon(QIcon(":/IQIYI_Player/Icons/drawer_left.svg"));
    }
}

void Player::OnOpenFolderClicker() {
    QString folderPath = QFileDialog::getExistingDirectory(this, "选择包含媒体文件的文件夹", QString(), QFileDialog::ShowDirsOnly | QFileDialog::DontResolveSymlinks);

    if (!folderPath.isEmpty()) {
        AddFolderToPlaylist(folderPath);
    }
}

void Player::OnPlayMediaFile(const QString& filePath) {
    if (filePath.isEmpty()) return;
    ui.stackedWidget->setCurrentIndex(1);                                                                               // 切换到第 1 页（OpenGL 视频黑屏区）

    m_audioProcessor->playFile(filePath);                                                                               // 同时启动音频播放与视频播放！
    m_videoProcessor->playFile(filePath);
    qDebug() << "正在播放音视频:" << filePath;
}

void Player::OnProgressSeek(int targetSec) {
    double sec = (double)targetSec;
    if (m_audioProcessor) {                                                                                             // 音频跳转
        m_audioProcessor->seek(sec);
    }

    if (m_videoProcessor) {                                                                                             // 视频同时跳转
        m_videoProcessor->seek(sec);
    }

    ui.lblTime->setText(formatRemainingTime(sec, m_totalDurationSec));                                                  // Seek 触发瞬间立刻刷新剩余时间，避免界面显示卡顿
    qDebug() << "音视频同时跳转到:" << sec << "秒";
}