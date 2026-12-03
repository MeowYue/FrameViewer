#include "media/FrameCache.h"
#include "media/VideoSource.h"

#include <QCoreApplication>
#include <QFile>
#include <QTemporaryDir>
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <stdexcept>
#include <thread>

namespace {
using namespace fv;
constexpr qint64 block = 4LL << 20;
using Stream = std::shared_ptr<FrameCacheStream>;

void check(bool ok, const char *message) {
    if (!ok) throw std::runtime_error(message);
}

bool insert(const Stream &stream, int ordinal, qint64 size = block) {
    auto frame = std::make_shared<VideoFrame>();
    frame->ordinal = ordinal;
    frame->bytes = size;
    return stream->put(ordinal, std::move(frame));
}

void fill(const Stream &s, int at, int count) {
    s->setTarget(at);
    for (int i = 0; i < 3 * count; ++i) {
        const int next = s->nextMissing(at, count, block);
        if (next < 0) return;
        check(insert(s, next), "scheduler dispatched a frame that could not fit");
    }
    throw std::runtime_error("prefetch did not settle at its limits");
}

void checkRatio() {
    auto s = FrameCacheStream::standalone("ratio", 100 * block);
    fill(s, 200, 400);
    check(s->bytes() == 100 * block && s->ranges() == QVector<std::pair<int,int>>{{168,267}},
          "400 MiB was not divided before and after the cursor");
    fill(s, 5, 400);
    check(s->ranges() == QVector<std::pair<int,int>>{{0,99}}, "unused pre-roll did not spill past the cursor");
    fill(s, 392, 400);
    check(s->ranges() == QVector<std::pair<int,int>>{{300,399}}, "unused post-roll did not spill before the cursor");
    auto variable = FrameCacheStream::standalone("mixed sizes", 100 * block);
    variable->setTarget(200);
    for (int i = 0; i < 1200; ++i) {
        const int f = variable->nextMissing(200, 400, block);
        if (f < 0) break;
        check(insert(variable, f, f < 200 ? 2 * block : block), "variable-size admission");
    }
    const auto spans = variable->ranges();
    check(spans.size()==1 && spans[0].first==184 && spans[0].second==267 && variable->bytes()==100*block,
          "before/after quotas should use bytes even when frame sizes vary");

    s->setStandaloneBudget(500 * block);
    fill(s, 200, 400);
    check(s->ranges() == QVector<std::pair<int,int>>{{0,399}}, "ample budget failed to load the whole movie");
}

void checkTabAndFileOrder(const QString &path) {
    FrameCachePool pool({64LL << 30, 64 * block, 6 * block, 33});
    pool.setActiveProject(10);
    auto a = pool.open(10, path);
    a->setTarget(30);
    for (int f : {1,2,3}) check(insert(a,f), "fill tab A");
    for (int f : {2,1,3}) check(bool(a->image(f)), "touch tab A in deliberately different order");
    pool.setActiveProject(20);
    auto b = pool.open(20, path);
    b->setTarget(30);
    for (int f : {10,11}) check(insert(b,f), "fill tab B");
    pool.setActiveProject(30);
    // A lexical alias for the same physical file must share its ceiling.
    auto c = pool.open(30, QFileInfo(path).dir().filePath("./" + QFileInfo(path).fileName()));
    c->setTarget(42);
    check(insert(c,42) && insert(c,43) && insert(c,44), "active source failed to displace background data");
    check(a->contains(3) && !a->contains(1) && !a->contains(2) && b->count()==2,
          "oldest inactive tab and its least recently viewed frames must go first");
    check(pool.cachedBytes()==6*block && pool.projectBytes(30)==3*block, "incorrect shared-file accounting");
    check(!insert(a,19) && c->count()==3, "inactive prefetch displaced an active frame");
    const auto revision=a->revision();
    check(insert(c,45) && a->count()==0 && a->revision()>revision, "external eviction did not invalidate ready spans");
}

void checkActiveLruAndProjectLimits() {
    FrameCachePool pool({64LL << 30, 3*block, 64*block, 50});
    pool.setActiveProject(1);
    auto a=pool.open(1,"a"), b=pool.open(1,"b");
    a->setTarget(10);
    b->setTarget(10);
    check(insert(a,1) && insert(a,2) && insert(b,3), "active fills");
    for (auto [s,f]: {std::pair{a,2},std::pair{b,3},std::pair{a,1}})
        check(bool(s->image(f)), "record active use");
    b->setTarget(4);
    check(insert(b,4) && !a->contains(2) && a->contains(1) && b->contains(3),
          "single active tab did not evict the least recently viewed frame across its files");
    check(pool.projectBytes(1)==3*block, "per-project ceiling exceeded");
    auto tiny=FrameCacheStream::standalone("tiny", 1);
    tiny->setTarget(20);
    check(insert(tiny,20) && !insert(tiny,21) && tiny->count()==1, "sub-frame budget must retain demanded frame only");
    tiny->setTarget(21);
    check(insert(tiny,21) && tiny->count()==1 && !tiny->contains(20), "oversized single demand did not replace prior frame");
}

void checkBackgroundDemandAndProvisionalStorage() {
    FrameCachePool pool({64LL << 30, 64 * block, 2 * block, 33});
    pool.setActiveProject(1);
    auto a = pool.open(1, "shared media");
    a->setTarget(8);
    check(insert(a, 8) && a->image(8), "serve initially visible capture");
    pool.setActiveProject(2);
    auto b = pool.open(2, "shared media");
    b->setTarget(11);
    check(insert(b, 11) && insert(b, 12) && !a->contains(8), "evict inactive target");
    check(a->nextMissing(8, 80, block) == -1, "idle decoder immediately refilled its evicted target");
    a->setTarget(8);
    check(a->nextMissing(8, 80, block) == 8 && insert(a, 8) && a->image(8),
          "same-position explicit background capture could not rearm an evicted target");
    check(b->contains(11) && !b->contains(12), "background demand removed displayed foreground frame");

    auto provisional = b->sibling();
    provisional->prefer();
    provisional->setTarget(14);
    check(insert(provisional, 14) && provisional->peek(14), "sparse source frame was not admitted");
    check(pool.cachedBytes() == 2 * block && b->contains(11) && !a->contains(8),
          "sparse buffers must count against the same shared file");
    b->prefer();
    b->setTarget(14);
    auto image = provisional->take(14);
    check(image && b->put(14, image) && !provisional->contains(14) && pool.cachedBytes() == 2 * block,
          "promoting a verified sparse frame must transfer its memory charge");
}

void checkDistantScrubLease() {
    FrameCachePool pool({64LL << 30, 64 * block, 64 * block, 33});
    pool.setActiveProject(1);
    auto known = pool.open(1, "long clip");
    auto sparse = known->sibling();
    fill(known, 0, 400);
    check(known->count() == 64 && known->image(0), "failed to warm movie head");
    known->setTarget(200);
    sparse->prefer();
    fill(sparse, 200, 400);
    check(known->count() == 0 && sparse->count() == 64, "provisional PTS cache received only part of the source lease");
    check(!known->wants(201, 200, 400, block) && !insert(known,201),
          "opportunistic index scan reclaimed the foreground sparse neighborhood");
    known->prefer();
    fill(known, 210, 400);
    check(known->count() >= 63 && known->contains(210) && pool.cachedBytes() <= 64*block,
          "returning to an indexed prefix failed to recover the source lease");
}

void checkProcessPressure() {
    FrameCachePool pool({64LL << 30, 100*block, 100*block, 70});
    check(pool.processBytes()>0, "process resident memory unavailable");
    pool.setActiveProject(1);
    auto a=pool.open(1,"pressure");
    fill(a,40,80);
    check(a->count()==80, "warm whole source");
    pool.setLimits({1, 100*block, 100*block, 70});
    const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(4);
    while (a->count()>1 && std::chrono::steady_clock::now()<deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    check(a->count()==1 && a->contains(40) && a->nextMissing(40,80,block)<0,
          "reducing process memory target should shed unpinned frames and stop speculative decoding");
}
void checkRealFrameRelease(const QString &path) {
    constexpr qint64 MiB = 1LL << 20;
    FrameCachePool pool({2LL << 30, 512 * MiB, 512 * MiB, 33});
    pool.setActiveProject(1);
    const qint64 baseline = pool.processBytes();
    auto stream = pool.open(1, path);
    VideoSource source(path, stream);
    source.request(100);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    while (source.cachedFrames() < 240 && std::chrono::steady_clock::now() < deadline) {
        if (!source.info().error.isEmpty()) throw std::runtime_error(source.info().error.toStdString());
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    check(source.cachedFrames() == 240, "unable to fill generated H.264 fixture");
    std::this_thread::sleep_for(std::chrono::milliseconds(450));
    const qint64 warm = pool.processBytes();
    const qint64 cached = pool.cachedBytes();
    check(cached > 100 * MiB, "physical-memory fixture no longer exercises large native-plane allocations");
    pool.setLimits({2LL << 30, 2 * MiB, 2 * MiB, 33});
    // Sampled process memory includes variation outside the cache. Under OS
    // compression/working-set trimming require only a fraction of the memory
    // actually observed to return, with the codec and presented frame still alive.
    const qint64 reduction = std::clamp<qint64>((warm - baseline) / 3, 0, cached / 3);
    const auto timeout = std::chrono::steady_clock::now() + std::chrono::seconds(8);
    while ((pool.cachedBytes() > 2 * MiB || pool.processBytes() > warm - reduction) &&
           std::chrono::steady_clock::now() < timeout)
        std::this_thread::sleep_for(std::chrono::milliseconds(30));
    std::printf("Open H.264 cache %.1f -> %.1f MiB; process %.1f -> %.1f MiB\n",
                cached / double(MiB), pool.cachedBytes() / double(MiB),
                warm / double(MiB), pool.processBytes() / double(MiB));
    check(pool.cachedBytes() <= 2 * MiB && pool.processBytes() <= warm - reduction,
          "evicted native frame buffers stayed resident while their source remained open");
    check(bool(source.image(100)), "memory sweep evicted the reviewed frame");
}
}

int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    try {
        QTemporaryDir dir;
        QFile file(dir.filePath("clip"));
        check(file.open(QIODevice::WriteOnly), "create cache identity fixture");
        file.close();
        checkRatio();
        checkTabAndFileOrder(file.fileName());
        checkActiveLruAndProjectLimits();
        checkBackgroundDemandAndProvisionalStorage();
        checkDistantScrubLease();
        checkProcessPressure();
        if (argc == 2) checkRealFrameRelease(QString::fromLocal8Bit(argv[1]));
    } catch(const std::exception &error) {
        std::fprintf(stderr, "%s\n", error.what());
        return 1;
    }
}
