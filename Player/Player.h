#pragma once

#include <QMainWindow>                                          // Qt 主窗口基类
#include <QPoint>                                               // 二维坐标点 (用于窗口拖拽偏移量计算)
#include "ui_Player.h"                                          // Qt Designer 生成的界面类

class QMouseEvent;                                              // 前置声明鼠标事件类 (减少头文件依赖)
class NDIManager;                                               // 前置声明 NDI 推拉流管理类
class MediaProcessor;                                           // 前置声明统一媒体总控类

class Player : public QMainWindow
{
    Q_OBJECT

public:
    explicit Player(QWidget* parent = nullptr);                 // 构造函数
    ~Player() override;                                         // 析构函数

private:
    void InitUI();                                              // 初始化界面外观、组件属性与子引擎
    void InitConnections();                                     // 集中绑定 UI 控件与媒体引擎信号槽
    void AddFolderToPlaylist(const QString& folderPath);        // 扫描指定文件夹并挂载媒体节点至播放列表
    QString formatRemainingTime(double currentSec, double totalSec); // 计算并格式化剩余时间 (例如 "-03:45")

protected:
    void mousePressEvent(QMouseEvent* event) override;          // 鼠标按下事件 (判定是否在标题栏触发窗口拖拽)
    void mouseMoveEvent(QMouseEvent* event) override;           // 鼠标移动事件 (执行无边框窗口跟随移动)
    void mouseReleaseEvent(QMouseEvent* event) override;        // 鼠标释放事件 (结束窗口拖拽状态)

private slots:
    void OnPinBtnClicked();                                     // 顶部置顶按钮：切换窗口置顶状态
    void OnMinBtnClicked();                                     // 顶部最小化按钮
    void OnMaxBtnClicked();                                     // 顶部最大化/还原按钮
    void OnCloseBtnClicked();                                   // 顶部关闭按钮

    void OnOpenBtnClicked();                                    // 点击打开单个文件 (兼容图片/音频/视频)
    void OnDrawerBtnClicked();                                  // 点击右侧抽屉拉手 (展开/收起播放列表)
    void OnOpenFolderClicked();                                 // 点击导入文件夹至播放列表

    void OnPlayMediaFile(const QString& filePath);              // 统一播放入口 (由 MediaProcessor 自动分流)
    void OnProgressSeek(int targetSec);                         // 进度条拖动/点击跳转响应

private:
    Ui::PlayerClass ui;                                         // UI 界面对象
    QPoint m_dragPos;                                           // 拖拽起点偏移量
    bool m_isDragging = false;                                  // 是否处于合法标题栏拖拽中 (防止拖动进度条误触移动窗口)
    bool m_isPinned = false;                                    // 当前窗口是否处于置顶状态
    double m_totalDurationSec = 0.0;                            // 当前媒体总时长缓存 (单位：秒)

    NDIManager* m_ndiManager = nullptr;                         // NDI 推拉流管理器
    MediaProcessor* m_mediaProcessor = nullptr;                 // 统一媒体分流与播放总控引擎
};