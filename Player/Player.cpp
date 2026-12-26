#include "Player.h"
#include "NDIManager/NDIManager.h"                              // 引入 NDI 推拉流模块
#include "MediaProcessor/MediaProcessor.h"                      // 引入统一媒体总控模块
#include <QDir>                                                 // 目录遍历工具
#include <QFileDialog>                                          // 系统文件/文件夹选择对话框
#include <QMessageBox>                                          // 消息提示弹窗
#include <QTreeWidgetItem>                                      // 树形播放列表节点
#include <QHeaderView>                                          // 树表头自适应控制
#include <QMouseEvent>                                          // 鼠标事件定义
#include <QDebug>                                               // 调试日志

Player::Player(QWidget* parent) : QMainWindow(parent)
{
    ui.setupUi(this);                                           // 加载 .ui 布局
    InitUI();                                                   // 初始化界面样式与子引擎
    InitConnections();                                          // 集中绑定全部信号槽
}

Player::~Player() {
    if (m_mediaProcessor) {
        m_mediaProcessor->stop();                               // 窗口销毁前先安全停止后台所有音视频解码线程
    }
}

void Player::InitUI() {
    setWindowFlags(Qt::FramelessWindowHint | Qt::WindowMinMaxButtonsHint); // 去掉系统原生标题栏边框
    ui.widgetPlaylist->hide();                                  // 启动时默认收起右侧播放列表抽屉

    QPixmap pix(":/IQIYI_Player/Icons/folder.png");             // 加载欢迎页 3D 文件夹插画并高清等比缩放
    ui.lblIllustration->setPixmap(pix.scaled(QSize(400, 320), Qt::KeepAspectRatio, Qt::SmoothTransformation));

    // 配置右侧树形播放列表列宽与交互策略
    ui.treeWidgetPlaylist->header()->setSectionResizeMode(0, QHeaderView::Stretch); // 第 0 列文件名占满剩余宽度
    ui.treeWidgetPlaylist->header()->setSectionResizeMode(1, QHeaderView::Fixed);   // 第 1 列固定紧凑宽度显示统计/时长
    ui.treeWidgetPlaylist->header()->resizeSection(1, 60);
    ui.treeWidgetPlaylist->setSelectionBehavior(QAbstractItemView::SelectRows);     // 开启整行选中
    ui.treeWidgetPlaylist->setIndentation(18);                  // 子节点缩进像素
    ui.treeWidgetPlaylist->setFocusPolicy(Qt::NoFocus);         // 去除选中时的虚线聚焦框

    m_mediaProcessor = new MediaProcessor(this);                // 实例化统一媒体调度总控 (内部管理图片/音频/视频三引擎)

    /*
    m_ndiManager = new NDIManager(this);                        // 预留：需要开启 NDI 推拉流时取消此块注释即可
    m_ndiManager->startSend("IQIYI_Player_Live");               // 开启局域网 NDI 广播源
    */
}

void Player::InitConnections() {
    // 1. 顶部自定义标题栏控制按钮
    connect(ui.btnPin, &QPushButton::clicked, this, &Player::OnPinBtnClicked);
    connect(ui.btnMin, &QPushButton::clicked, this, &Player::OnMinBtnClicked);
    connect(ui.btnMax, &QPushButton::clicked, this, &Player::OnMaxBtnClicked);
    connect(ui.btnClose, &QPushButton::clicked, this, &Player::OnCloseBtnClicked);

    // 2. 文件/文件夹导入与抽屉拉手按钮
    connect(ui.btnOpen, &QPushButton::clicked, this, &Player::OnOpenBtnClicked);
    connect(ui.btnAddFile, &QPushButton::clicked, this, &Player::OnOpenBtnClicked);
    connect(ui.btnDrawer, &QPushButton::clicked, this, &Player::OnDrawerBtnClicked);
    connect(ui.btnListAdd, &QPushButton::clicked, this, &Player::OnOpenFolderClicked);

    // 3. 播放列表双击与进度条跳转
    connect(ui.treeWidgetPlaylist, &QTreeWidget::itemDoubleClicked, this, [this](QTreeWidgetItem* item, int /*column*/) {
        QString filePath = item->data(0, Qt::UserRole).toString(); // 取出节点绑定的本地绝对路径
        if (!filePath.isEmpty()) {
            OnPlayMediaFile(filePath);
        }
        });
    connect(ui.sliderProgress, &PlayerSlider::sigProgressSeek, this, &Player::OnProgressSeek);

    // 4. 绑定 MediaProcessor 统一输出信号
    connect(m_mediaProcessor, &MediaProcessor::sigMediaTypeChanged, this, [this](MediaType type) {
        if (type == MediaType::Image || type == MediaType::Video) {
            ui.stackedWidget->setCurrentIndex(1);               // 图片和视频切到 OpenGL 渲染页
        }
        else if (type == MediaType::Audio) {
            ui.stackedWidget->setCurrentIndex(0);               // 纯音频保留在欢迎页 (避免黑屏)
        }
        });

    connect(m_mediaProcessor, &MediaProcessor::sigVideoFrameReady, this, [this](const MediaVideoFrame& frame) {
        ui.openGLWidget->renderFrame(frame.rgbaData, frame.width, frame.height); // 驱动 OpenGL 绘制 RGBA 画面
        // if (m_ndiManager) m_ndiManager->sendVideoFrame(...); // 预留：同步推流视频至 NDI (需与 NDI 统一为 RGBA)
        });

    connect(m_mediaProcessor, &MediaProcessor::sigAudioFrameReady, this, [this](const MediaAudioFrame& frame) {
        Q_UNUSED(frame);
        // if (m_ndiManager) m_ndiManager->sendAudioFrame(frame.pcmData.data(), (int)frame.pcmData.size(), frame.sampleRate, frame.channels);
        });

    connect(m_mediaProcessor, &MediaProcessor::sigDurationChanged, this, [this](double totalSec) {
        m_totalDurationSec = totalSec;                          // 记录媒体总时长
        ui.sliderProgress->setRange(0, static_cast<int>(totalSec)); // 更新进度条量程
        ui.lblTime->setText(formatRemainingTime(0.0, totalSec)); // 初始显示总剩余时间
        });

    connect(m_mediaProcessor, &MediaProcessor::sigPositionChanged, this, [this](double curSec) {
        ui.lblTime->setText(formatRemainingTime(curSec, m_totalDurationSec)); // 更新剩余倒计时
        if (!ui.sliderProgress->isSliderDown()) {               // 仅在用户未按住滑块拖动时自动推进进度条
            ui.sliderProgress->setValue(static_cast<int>(curSec));
        }
        });

    connect(m_mediaProcessor, &MediaProcessor::sigMediaFinished, this, [this]() {
        ui.lblTime->setText("-00:00");                          // 播放结束，时间归零
        });

    connect(m_mediaProcessor, &MediaProcessor::sigMediaError, this, [this](const QString& errorMsg) {
        QMessageBox::warning(this, "播放提示", errorMsg);        // 弹出错误提醒 (如损坏或不支持格式)
        });

    /*
    // 5. 预留：NDI 拉流信号接入 MediaProcessor 统一输出
    connect(m_ndiManager, &NDIManager::sigVideoReceived, this, [this](std::vector<uint8_t> rgbaData, int w, int h) {
        ui.stackedWidget->setCurrentIndex(1);
        m_mediaProcessor->pushExternalVideo(rgbaData.data(), (int)rgbaData.size(), w, h);
    });
    connect(m_ndiManager, &NDIManager::sigAudioReceived, this, [this](std::vector<uint8_t> pcm16, int sampleRate, int channels) {
        static int currentRate = 0;
        if (currentRate != sampleRate) {
            m_mediaProcessor->startExternalStream(sampleRate, channels);
            currentRate = sampleRate;
        }
        m_mediaProcessor->pushExternalAudio(pcm16.data(), (int)pcm16.size());
    });
    */
}

QString Player::formatRemainingTime(double currentSec, double totalSec) {
    if (totalSec <= 0.0) {
        return "-00:00";                                        // 无时长 (如图片) 时显示默认值
    }

    double remaining = totalSec - currentSec;                   // 计算剩余秒数
    if (remaining < 0.0) remaining = 0.0;

    int totalSeconds = static_cast<int>(remaining);
    int minutes = totalSeconds / 60;
    int seconds = totalSeconds % 60;
    int hours = minutes / 60;

    if (hours > 0) {                                            // 超过 1 小时显示 "-HH:MM:SS"
        minutes %= 60;
        return QString("-%1:%2:%3")
            .arg(hours, 2, 10, QChar('0'))
            .arg(minutes, 2, 10, QChar('0'))
            .arg(seconds, 2, 10, QChar('0'));
    }
    return QString("-%1:%2")                                    // 1 小时以内显示 "-MM:SS"
        .arg(minutes, 2, 10, QChar('0'))
        .arg(seconds, 2, 10, QChar('0'));
}

void Player::AddFolderToPlaylist(const QString& folderPath) {
    if (folderPath.isEmpty()) return;

    QDir dir(folderPath);
    if (!dir.exists()) return;

    QStringList nameFilters;                                    // 与 MediaProcessor 支持的格式后缀保持一致
    nameFilters << "*.mp4" << "*.mkv" << "*.avi" << "*.flv" << "*.mov" << "*.ts" << "*.wmv"
        << "*.mp3" << "*.wav" << "*.flac" << "*.aac" << "*.ogg" << "*.m4a"
        << "*.jpg" << "*.jpeg" << "*.png" << "*.bmp" << "*.webp";

    QFileInfoList fileList = dir.entryInfoList(nameFilters, QDir::Files, QDir::Name);
    if (fileList.isEmpty()) {
        qDebug() << "该文件夹下没有可播放的媒体文件:" << folderPath;
        return;
    }

    QTreeWidgetItem* folderItem = new QTreeWidgetItem();        // 创建文件夹顶级父节点
    folderItem->setText(0, dir.dirName());
    folderItem->setText(1, QString("共%1个").arg(fileList.size()));
    folderItem->setTextAlignment(1, Qt::AlignRight | Qt::AlignVCenter);
    folderItem->setForeground(1, QBrush(QColor("#687c73")));

    for (const QFileInfo& fileInfo : fileList) {                // 挂载目录下所有媒体子节点
        QTreeWidgetItem* childItem = new QTreeWidgetItem();
        childItem->setText(0, fileInfo.fileName());
        childItem->setText(1, "--:--");
        childItem->setTextAlignment(1, Qt::AlignRight | Qt::AlignVCenter);
        childItem->setForeground(1, QBrush(QColor("#687c73")));
        childItem->setData(0, Qt::UserRole, fileInfo.absoluteFilePath()); // 缓存绝对路径供双击读取
        folderItem->addChild(childItem);
    }

    ui.treeWidgetPlaylist->addTopLevelItem(folderItem);
    folderItem->setExpanded(true);                              // 默认展开新导入的目录
    ui.stackedWidget_2->setCurrentIndex(1);                     // 切出空状态页面，显示播放列表
}

void Player::mousePressEvent(QMouseEvent* event) {
    // 仅当左键点击在顶部标题栏区域内时才启动窗口拖动 (防止拖动底部进度条时误拖整个窗口)
    if (event->button() == Qt::LeftButton && ui.widgetTitleBar->geometry().contains(event->pos())) {
        m_isDragging = true;
        m_dragPos = event->globalPosition().toPoint() - frameGeometry().topLeft();
        event->accept();
    }
}

void Player::mouseMoveEvent(QMouseEvent* event) {
    if (m_isDragging && (event->buttons() & Qt::LeftButton)) {
        move(event->globalPosition().toPoint() - m_dragPos);    // 跟随鼠标移动无边框窗口
        event->accept();
    }
}

void Player::mouseReleaseEvent(QMouseEvent* event) {
    if (event->button() == Qt::LeftButton) {
        m_isDragging = false;                                   // 结束拖拽状态
    }
    QMainWindow::mouseReleaseEvent(event);
}

void Player::OnPinBtnClicked() {
    m_isPinned = !m_isPinned;                                   // 切换置顶状态
    setWindowFlag(Qt::WindowStaysOnTopHint, m_isPinned);        // 设置或取消置顶标志
    show();                                                     // 修改 WindowFlag 后必须重新 show() 才会生效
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

void Player::OnOpenBtnClicked() {
    QString filePath = QFileDialog::getOpenFileName(
        this,
        "打开媒体文件",
        "",
        "媒体文件 (*.mp4 *.mkv *.avi *.flv *.mov *.ts *.mp3 *.wav *.flac *.aac *.jpg *.jpeg *.png *.bmp *.webp);;所有文件 (*.*)"
    );
    if (!filePath.isEmpty()) {
        OnPlayMediaFile(filePath);                              // 统一交由 MediaProcessor 自动分流播放
    }
}

void Player::OnDrawerBtnClicked() {
    bool isVisible = ui.widgetPlaylist->isVisible();            // 切换右侧播放列表抽屉的展开/收起
    ui.widgetPlaylist->setVisible(!isVisible);
    ui.btnDrawer->setIcon(QIcon(!isVisible ? ":/IQIYI_Player/Icons/drawer_right.svg" : ":/IQIYI_Player/Icons/drawer_left.svg"));
}

void Player::OnOpenFolderClicked() {
    QString folderPath = QFileDialog::getExistingDirectory(
        this, "选择包含媒体文件的文件夹", QString(),
        QFileDialog::ShowDirsOnly | QFileDialog::DontResolveSymlinks
    );
    if (!folderPath.isEmpty()) {
        AddFolderToPlaylist(folderPath);
    }
}

void Player::OnPlayMediaFile(const QString& filePath) {
    if (filePath.isEmpty() || !m_mediaProcessor) return;
    m_mediaProcessor->playFile(filePath);                       // 调用总控分流引擎 (图片/音频/视频自动识别播放)
}

void Player::OnProgressSeek(int targetSec) {
    if (!m_mediaProcessor) return;
    double sec = static_cast<double>(targetSec);
    m_mediaProcessor->seek(sec);                                // 通知当前活动引擎跳转
    ui.lblTime->setText(formatRemainingTime(sec, m_totalDurationSec)); // 瞬间刷新剩余时间，消除 UI 延迟感
}