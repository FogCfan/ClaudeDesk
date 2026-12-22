// Lecture vidéo et son sous macOS (voir VideoPlayer.h). Compilé avec ARC.
#include "ui/VideoPlayer.h"

#include <algorithm>
#include <cmath>

#import <AVFoundation/AVFoundation.h>
#import <CoreVideo/CoreVideo.h>
#import <QuartzCore/QuartzCore.h>

namespace ui {

namespace {

class MacVideo final : public VideoBackend {
public:
    explicit MacVideo(const std::string& path) {
        NSURL* url = [NSURL fileURLWithPath:[NSString stringWithUTF8String:path.c_str()]];
        item_ = [AVPlayerItem playerItemWithURL:url];
        player_ = [AVPlayer playerWithPlayerItem:item_];
        player_.actionAtItemEnd = AVPlayerActionAtItemEndPause;
    }
    ~MacVideo() override {
        [player_ pause];
        if (output_) [item_ removeOutput:output_];
        [player_ replaceCurrentItemWithPlayerItem:nil];
    }
    State state() override {
        if (item_.status == AVPlayerItemStatusFailed) return State::Failed;
        if (item_.status != AVPlayerItemStatusReadyToPlay) return State::Loading;
        if (!prepared_) prepare();
        return playable_ ? State::Ready : State::Failed;
    }
    void size(int& w, int& h) override { w = w_, h = h_; }
    double duration() override {
        const double d = CMTimeGetSeconds(item_.duration);
        return std::isfinite(d) && d > 0 ? d : 0;
    }
    double time() override {
        const double t = CMTimeGetSeconds(player_.currentTime);
        return std::isfinite(t) ? t : 0;
    }
    bool playing() override { return player_.rate != 0; }
    bool ended() override { return player_.rate == 0 && duration() > 0 && time() >= duration() - 0.05; }
    void play() override { [player_ play]; }
    void pause() override { [player_ pause]; }
    void seek(double s, bool exact) override {
        const CMTime tol = exact ? kCMTimeZero : CMTimeMakeWithSeconds(0.25, 600);
        [player_ seekToTime:CMTimeMakeWithSeconds(s, 600) toleranceBefore:tol toleranceAfter:tol];
    }
    void setVolume(float v) override { player_.volume = v; }
    bool frame(const std::function<void(const void*, int, int, int)>& use) override {
        if (!output_) return false;
        const CMTime t = [output_ itemTimeForHostTime:CACurrentMediaTime()];
        if (![output_ hasNewPixelBufferForItemTime:t]) return false;
        CVPixelBufferRef px = [output_ copyPixelBufferForItemTime:t itemTimeForDisplay:nullptr];
        if (!px) return false;
        CVPixelBufferLockBaseAddress(px, kCVPixelBufferLock_ReadOnly);
        if (const void* data = CVPixelBufferGetBaseAddress(px))
            use(data, (int)CVPixelBufferGetBytesPerRow(px), (int)CVPixelBufferGetWidth(px), (int)CVPixelBufferGetHeight(px));
        CVPixelBufferUnlockBaseAddress(px, kCVPixelBufferLock_ReadOnly);
        CVPixelBufferRelease(px);
        return true;
    }

private:
    void prepare() {
        prepared_ = true;
        AVAsset* asset = item_.asset;
        AVAssetTrack* video = [asset tracksWithMediaType:AVMediaTypeVideo].firstObject;
        playable_ = video != nil || [asset tracksWithMediaType:AVMediaTypeAudio].count > 0;
        if (!video) return;
        // Vidéo tournée (téléphone) : la composition redresse les images, que la sortie rendrait sinon couchées.
        if (!CGAffineTransformIsIdentity(video.preferredTransform))
            item_.videoComposition = [AVVideoComposition videoCompositionWithPropertiesOfAsset:asset];
        CGSize s = item_.presentationSize;
        if (s.width < 1 || s.height < 1) {
            const CGRect r = CGRectApplyAffineTransform(CGRectMake(0, 0, video.naturalSize.width, video.naturalSize.height), video.preferredTransform);
            s = r.size;
        }
        w_ = (int)std::lround(s.width), h_ = (int)std::lround(s.height);
        if (w_ < 1 || h_ < 1) {
            playable_ = false;
            return;
        }
        // 1920 px au plus : la visionneuse n'en montre pas davantage, et une vidéo 4K reste fluide.
        const double k = std::min(1.0, 1920.0 / std::max(w_, h_));
        output_ = [[AVPlayerItemVideoOutput alloc] initWithPixelBufferAttributes:@{
            (id)kCVPixelBufferPixelFormatTypeKey : @(kCVPixelFormatType_32BGRA),
            (id)kCVPixelBufferWidthKey : @(std::max(1, (int)(w_ * k))),
            (id)kCVPixelBufferHeightKey : @(std::max(1, (int)(h_ * k))),
        }];
        [item_ addOutput:output_];
    }

    AVPlayer* player_ = nil;
    AVPlayerItem* item_ = nil;
    AVPlayerItemVideoOutput* output_ = nil;
    int w_ = 0, h_ = 0;
    bool prepared_ = false, playable_ = false;
};

}  // namespace

std::unique_ptr<VideoBackend> createVideoBackend(const std::string& path) { return std::make_unique<MacVideo>(path); }

}  // namespace ui
