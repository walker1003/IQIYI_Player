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
#include "../ImageDecoder/ImageDecoder.h"
#include "ui_Player.h"

class Player : public QMainWindow
{
    Q_OBJECT

public:
    Player(QWidget *parent = nullptr);
    ~Player();

private:
    void InitUI();
    void AddFolderToPlaylist(QString& folderPath);

protected:
    void mousePressEvent(QMouseEvent* event);
    void mouseMoveEvent(QMouseEvent* event);

private slots:
    void OnMaxBtnClickd();
    void OnOpenBtnClickd();
    void OnDrawerBtnClickd();
    void OnOpenFolderClicker();    

private:
    Ui::PlayerClass ui;
    QPoint m_dragPos;
};

