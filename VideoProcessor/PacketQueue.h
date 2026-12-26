#pragma once

#include <deque>                                                // 双端队列容器
#include <mutex>                                                // 互斥锁
#include <condition_variable>                                   // 条件变量

struct AVPacket;                                                // 前置声明 FFmpeg 压缩包

struct PacketNode {                                             // 压缩包节点
    AVPacket* pkt = nullptr;                                    // 包指针 (为 nullptr 时代表 EOF 结束哨兵)
    int serial = 0;                                             // 所属时间线序列号 (每次 Seek 递增)
};

class PacketQueue {                                             // 线程安全的 AVPacket 缓冲队列 (供音频/视频复用)
public:
    PacketQueue() = default;                                    // 默认构造函数
    ~PacketQueue();                                             // 析构函数

    void start();                                               // 启动队列允许读写
    void abort();                                               // 中止队列并唤醒所有阻塞线程
    int flush();                                                // 清空残留旧包并递增序列号 (返回新序列号)

    bool push(const AVPacket* pkt);                             // 压入包 (内部自动 clone 引用计数，不阻塞防多流死锁)
    bool pop(AVPacket*& outPkt, int& outSerial, bool block = true); // 弹出包 (调用方使用完需 av_packet_free)

    int serial() const;                                         // 获取当前最新序列号
    int size() const;                                           // 获取当前积压包数量

private:
    std::deque<PacketNode> m_queue;                             // 底层包队列
    mutable std::mutex m_mutex;                                 // 互斥锁
    std::condition_variable m_condNotEmpty;                     // 队列非空唤醒信号

    int m_serial = 0;                                           // 当前序列号
    bool m_abort = false;                                       // 中止退出标志
};