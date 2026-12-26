#pragma once

#include <deque>                                                // 双端队列容器
#include <mutex>                                                // 互斥锁
#include <condition_variable>                                   // 条件变量

struct AVPacket;                                                // 前置声明 FFmpeg 压缩包结构

struct PacketNode {                                             // 压缩包节点
    AVPacket* pkt = nullptr;                                    // 包指针 (为 nullptr 时表示 EOF 末尾哨兵)
    int serial = 0;                                             // 序列号 (每次 Seek 递增，用于过滤过期旧包)
};

class PacketQueue {                                             // 线程安全的音频压缩包缓冲队列
public:
    PacketQueue() = default;                                    // 默认构造函数
    ~PacketQueue();                                             // 析构函数

    void start();                                               // 启动队列允许读写
    void abort();                                               // 中止队列并唤醒所有等待线程
    int flush();                                                // 清空残留旧包并递增序列号 (返回新序列号)

    bool push(const AVPacket* pkt);                             // 压入数据包 (传入 nullptr 代表 EOF)
    bool pop(AVPacket*& outPkt, int& outSerial, bool block = true); // 弹出数据包 (调用方用完需 av_packet_free)

    int serial() const;                                         // 获取当前最新序列号
    int size() const;                                           // 获取当前积压包数量

private:
    std::deque<PacketNode> m_queue;                             // 底层包队列
    mutable std::mutex m_mutex;                                 // 互斥锁
    std::condition_variable m_condNotEmpty;                     // 队列非空唤醒信号

    int m_serial = 0;                                           // 当前序列号
    bool m_abort = false;                                       // 中止退出标志
};