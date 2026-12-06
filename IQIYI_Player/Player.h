#pragma once

#include <QDir>
#include <QPoint>
#include <QMouseEvent>
#include <QMainWindow>
#include <QFileDialog>
#include <QMessageBox>
#include <QTreeWidgetItem>
#include <QHeaderView>
#include "ui_Player.h"

class AudioDecoder;
class VideoDecoder;
class NDIManager;

class Player : public QMainWindow
{
    Q_OBJECT

public:
    Player(QWidget* parent = nullptr);
    ~Player();

private:
    void InitUI();
    void AddFolderToPlaylist(const QString& folderPath);
    // 【修改】计算并格式化剩余时间（例如 "-03:45"）
    QString formatRemainingTime(double currentSec, double totalSec);

protected:
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;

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

    // 【新增】保存当前媒体的总时长（秒）
    double m_totalDurationSec = 0.0;

    NDIManager* m_ndiManager = nullptr;
};