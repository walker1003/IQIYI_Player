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

class AudioProcessor;
class VideoProcessor;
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
    QString formatRemainingTime(double currentSec, double totalSec); // 计算并格式化剩余时间（例如 "-03:45"）

protected:
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;

private slots:
    void OnPinBtnClicked();
    void OnMinBtnClicked();
    void OnMaxBtnClicked();
    void OnCloseBtnClicked();

    void OnOpenBtnClickd();
    void OnDrawerBtnClickd();

    void OnOpenFolderClicker();

    void OnPlayMediaFile(const QString& filePath);
    void OnProgressSeek(int targetSec);

private:
    Ui::PlayerClass ui;
    QPoint m_dragPos;

    AudioProcessor* m_audioProcessor = nullptr;
    VideoProcessor* m_videoProcessor = nullptr;

    double m_totalDurationSec = 0.0;                                // 保存当前媒体的总时长（秒）

    NDIManager* m_ndiManager = nullptr;
};