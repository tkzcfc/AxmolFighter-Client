#ifndef SPINE_SKELETONRENDERER_H_
#define SPINE_SKELETONRENDERER_H_

#include "spine.h"
#include "axmol.h"

namespace spine34
{

class AttachmentVertices;

class SkeletonRenderer : public ax::Node, public ax::BlendProtocol
{
public:
    CREATE_FUNC(SkeletonRenderer);
    static SkeletonRenderer* createWithData(spSkeletonData* skeletonData, bool ownsSkeletonData = false);
    static SkeletonRenderer* createWithFile(const std::string& skeletonDataFile, spAtlas* atlas, float scale = 1);
    static SkeletonRenderer* createWithFile(const std::string& skeletonDataFile, const std::string& atlasFile,
                                            float scale = 1);

    void update(float deltaTime) override;
    void draw(ax::Renderer* renderer, const ax::Mat4& transform, uint32_t transformFlags) override;
    virtual void drawDebug(ax::Renderer* renderer, const ax::Mat4& transform, uint32_t transformFlags);
    ax::Rect getBoundingBox() const override;
    void onEnter() override;
    void onExit() override;

    spSkeleton* getSkeleton();

    void setTimeScale(float scale);
    float getTimeScale() const;

    void setDebugSlotsEnabled(bool enabled);
    bool getDebugSlotsEnabled() const;

    void setDebugBonesEnabled(bool enabled);
    bool getDebugBonesEnabled() const;

    void updateWorldTransform();

    void setToSetupPose();
    void setBonesToSetupPose();
    void setSlotsToSetupPose();

    spBone* findBone(const std::string& boneName) const;
    spSlot* findSlot(const std::string& slotName) const;

    bool setSkin(const std::string& skinName);
    bool setSkin(const char* skinName);

    spAttachment* getAttachment(const std::string& slotName, const std::string& attachmentName) const;
    bool setAttachment(const std::string& slotName, const std::string& attachmentName);
    bool setAttachment(const std::string& slotName, const char* attachmentName);

    void setBlendFunc(const ax::BlendFunc& blendFunc) override;
    const ax::BlendFunc& getBlendFunc() const override;
    void setOpacityModifyRGB(bool value) override;
    bool isOpacityModifyRGB() const override;

    public:
    SkeletonRenderer();
    SkeletonRenderer(spSkeletonData* skeletonData, bool ownsSkeletonData = false);
    SkeletonRenderer(const std::string& skeletonDataFile, spAtlas* atlas, float scale = 1);
    SkeletonRenderer(const std::string& skeletonDataFile, const std::string& atlasFile, float scale = 1);

    virtual ~SkeletonRenderer();

    void initWithData(spSkeletonData* skeletonData, bool ownsSkeletonData = false);
    void initWithJsonFile(const std::string& skeletonDataFile, spAtlas* atlas, float scale = 1, bool thread = false);
    void initWithJsonFile(const std::string& skeletonDataFile, const std::string& atlasFile, float scale = 1);
    void initWithBinaryFile(const std::string& skeletonDataFile, spAtlas* atlas, float scale = 1, bool thread = false);
    void initWithBinaryFile(const std::string& skeletonDataFile, const std::string& atlasFile, float scale = 1);

    virtual void initialize();

protected:
    void setSkeletonData(spSkeletonData* skeletonData, bool ownsSkeletonData);
    virtual AttachmentVertices* getAttachmentVertices(spRegionAttachment* attachment) const;
    virtual AttachmentVertices* getAttachmentVertices(spMeshAttachment* attachment) const;

    bool _ownsSkeletonData       = false;
    spAtlas* _atlas              = nullptr;
    spAttachmentLoader* _attachmentLoader = nullptr;
    ax::BlendFunc _blendFunc;
    float* _worldVertices        = nullptr;
    bool _premultipliedAlpha     = false;
    spSkeleton* _skeleton        = nullptr;
    float _timeScale             = 1.0f;
    bool _debugSlots             = false;
    bool _debugBones             = false;
    std::string _filePath;
};

}  // namespace spine34

#endif /* SPINE_SKELETONRENDERER_H_ */
