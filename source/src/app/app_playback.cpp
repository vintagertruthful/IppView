#include "app.h"

namespace ippview::viewer {

void App::startAnimation() {
    if (inWebtoon() || image_.animationFrames < 2) return;
    if (!animationWorker_) {
        try {
            animationWorker_ = std::make_unique<AnimationWorker>(window, animationFrameReady, AnimationPlayback{});
        } catch (const std::exception&) {
            return;
        }
    }
    animationPlaying_ = true;
    animationEnded_ = false;
    animationIndex_ = 0;
    animationDelay_ = image_.animationFirstDelay;
    ++animationSession_;
    animationDue_ = Clock::now() + std::chrono::milliseconds(animationDelay_);
    animationBar_->start(image_.animationFrames);
    requestAnimationFrame();
}

void App::stopAnimation() {
    KillTimer(window, playbackTimer);
    if (animationBar_) animationBar_->hide();
    if (animationWorker_ && image_.animationFrames >= 2) animationWorker_->submit({});
    animationPlaying_ = animationEnded_ = animationRequestPending_ = false;
    pendingAnimationFrame_.reset();
    animationSeekTarget_.reset();
}

void App::syncAnimationBar() {
    animationBar_->update(animationSeekTarget_.value_or(animationIndex_), animationPlaying_, animationSeekTarget_.has_value());
}

void App::animationAction(AnimationAction action, unsigned index) {
    if (image_.animationFrames < 2 || !hasImage()) return;
    const unsigned selected = animationSeekTarget_.value_or(animationIndex_);
    switch (action) {
    case AnimationAction::Toggle:
        if (!animationPlaying_) {
            if (animationEnded_) { seekAnimation(0, true); return; }
            animationPlaying_ = true;
            animationDue_ = Clock::now() + std::chrono::milliseconds(animationDelay_);
            if (pendingAnimationFrame_) advanceAnimation();
            else if (!animationRequestPending_) requestAnimationFrame();
            break;
        }
        [[fallthrough]];
    case AnimationAction::Pause:
        animationPlaying_ = false;
        KillTimer(window, playbackTimer);
        break;
    case AnimationAction::Back: if (selected) seekAnimation(selected - 1); return;
    case AnimationAction::Next: if (selected + 1 < image_.animationFrames) seekAnimation(selected + 1); return;
    case AnimationAction::Seek: seekAnimation(index); return;
    case AnimationAction::Save:
        if (animationSeekTarget_) return;
        animationAction(AnimationAction::Pause, 0);
        outputPicture(ExportFrame);
        return;
    }
    syncAnimationBar();
}

void App::seekAnimation(unsigned index, bool play) {
    index = std::min(index, image_.animationFrames - 1);
    KillTimer(window, playbackTimer);
    animationPlaying_ = play;
    if (!play && !animationSeekTarget_ && index == animationIndex_) { syncAnimationBar(); return; }
    if (!play && animationSeekTarget_ == index) { syncAnimationBar(); return; }
    animationEnded_ = false;
    if (pendingAnimationFrame_ && pendingAnimationFrame_->index == index) {
        auto frame = std::exchange(pendingAnimationFrame_, std::nullopt);
        presentAnimationFrame(*frame);
        if (animationPlaying_) requestAnimationFrame();
        syncAnimationBar();
        return;
    }
    pendingAnimationFrame_.reset();
    animationSeekTarget_ = index;
    requestAnimationFrame(index);
    syncAnimationBar();
}

void App::requestAnimationFrame(std::optional<unsigned> target) {
    animationRequestPending_ = true;
    AnimationRequest request{current_, image_.fileBytes, image_.modified, image_.preview.width,
                        image_.preview.height, image_.animation, animationSession_, 0, target,
                        prefs_.autoExif, prefs_.embeddedIcc, renderer_->needsLinearPixels(), image_.archiveData};
    request.jxlTimeline = image_.jxlTimeline;
#ifdef IPPVIEW_IPPSTILL_SEQUENCE
    request.ippStillSequence = image_.backend == ippStillSequenceBackend;
#endif
    animationWorker_->submit(std::move(request));
}

void App::applyAnimationFrame() {
    // A file change can release the worker after its window message was posted.
    if (!animationWorker_) return;
    auto completed = animationWorker_->take();
    if (!completed || !animationRequestPending_ || completed->first.session != animationSession_) return;
    animationRequestPending_ = false;
    animationSeekTarget_.reset();
    if (completed->second.pixels.bgra.empty()) {
        animationPlaying_ = false;
        animationEnded_ = true;
        syncAnimationBar();
        return;
    }
    if (completed->first.target) {
        presentAnimationFrame(completed->second);
        if (animationPlaying_) requestAnimationFrame();
        syncAnimationBar();
        return;
    }
    pendingAnimationFrame_ = std::move(completed->second);
    advanceAnimation();
}

bool App::presentAnimationFrame(AnimationFrame& frame) {
    if (!renderer_->updateFrame(frame.pixels)) {
        animationPlaying_ = false;
        animationEnded_ = true;
        return false;
    }
    if (externalOverview_) {
        navigator_->setThumbnail(frame.pixels);
        syncNavigator();
    }
    visionPreview_ = std::make_shared<PixelBuffer>(std::move(frame.pixels));
    animationIndex_ = frame.index;
    animationDelay_ = frame.delayMs;
    animationDue_ = Clock::now() + std::chrono::milliseconds(animationDelay_);
    invalidateCanvas();
    return true;
}

void App::advanceAnimation() {
    KillTimer(window, playbackTimer);
    if (!animationPlaying_ || !pendingAnimationFrame_ || IsIconic(window)) return;
    const auto remaining = animationDue_ - Clock::now();
    if (remaining > Clock::duration::zero()) {
        const auto ms = std::chrono::ceil<std::chrono::milliseconds>(remaining);
        if (!SetTimer(window, playbackTimer, static_cast<UINT>(ms.count()), nullptr))
            animationAction(AnimationAction::Pause, 0);
        return;
    }
    auto frame = std::exchange(pendingAnimationFrame_, std::nullopt);
    if (presentAnimationFrame(*frame)) requestAnimationFrame();
    syncAnimationBar();
}

bool App::canPlayLivePhoto() const {
    return prefs_.livePhotoPlayback && livePhoto_.has_value() && hasSourceFile() && !inWebtoon() &&
           !loading_ && !visionCrop_ && !liveVideo_ && !slideshow_ && renderer_ && !renderer_->transparent();
}

void App::resetLivePhoto() {
    if (liveProbe_) liveProbe_->cancel();
    if (liveClip_) liveClip_->cancel();
    livePhoto_.reset();
    liveClipPreparing_ = false;
    const auto old = std::exchange(liveVideo_, nullptr);
    if (old && IsWindow(old)) DestroyWindow(old);
}

void App::probeLivePhoto() {
    if (!prefs_.livePhotoPlayback || !hasSourceFile() || loading_ || inWebtoon() || image_.animationFrames > 1) return;
    if (!livePhotoExtension(current_.extension().native())) return;
    if (!liveProbe_) liveProbe_ = std::make_unique<LatestWorker<LivePhotoProbe, std::optional<LivePhoto>>>(
        window, livePhotoReady, findLivePhoto);
    liveProbe_->submit({current_});
}

void App::playLivePhoto() {
    if (!canPlayLivePhoto() || liveClipPreparing_) return;
    if (!liveClip_) liveClip_ = std::make_unique<LatestWorker<LiveClipRequest, std::shared_ptr<LiveClip>>>(
        window, liveClipReady, prepareLiveClip);
    liveClipPreparing_ = true;
    liveClip_->submit({*livePhoto_});
}

} // namespace ippview::viewer
