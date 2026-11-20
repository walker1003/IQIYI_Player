#pragma once
#include <QDir>
#include <QPoint>
#include <QMouseEvent>
#include <QMainWindow>
#include <QFileDialog>
#include <QMessageBox>
#include <QTreeWidgetItem>
#include <QHeaderView>
#include <QFileDialog>
#include "ui_Player.h"

class AudioDecoder;
class VideoDecoder;

class Player : public QMainWindow
{
    Q_OBJECT

public:
    Player(QWidget *parent = nullptr);
    ~Player();
    void updateProgress(qint64 currentMs, qint64 totalMs); // 更新播放进度（传入当前毫秒数和总毫秒数）

private:
    void InitUI();
    void AddFolderToPlaylist(QString& folderPath);
    QString formatTime(qint64 ms); // 毫秒转 "01:23" 格式辅助函数

protected:
    void mousePressEvent(QMouseEvent* event);
    void mouseMoveEvent(QMouseEvent* event);

private slots:
    void OnMaxBtnClickd();
    void OnOpenBtnClickd();
    void OnDrawerBtnClickd();
    void OnOpenFolderClicker();
    void OnPlayMediaFile(const QString& filePath);
    void OnProgressSeek(int targetSec);

private:
    Ui::PlayerClass ui;
    QPoint m_dragPos;

    AudioDecoder* m_audioDecoder = nullptr;
    VideoDecoder* m_videoDecoder = nullptr;
};

