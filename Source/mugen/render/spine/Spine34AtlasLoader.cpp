#include "mugen/render/spine/Spine34AtlasLoader.h"

#if MG_SPINE_USE_3_4

#    include "spine_3_4/AtlasAttachmentLoader.h"
#    include "spine_3_4/extension.h"

namespace mugen
{
namespace
{

// 在应用边界补齐缺图 attachment，保持原生 reader 的字节消费和引用解析。
class AtlasLoader final : public spAttachmentLoader
{
public:
    // 使用 Spine 分配器，与 spAttachmentLoader_dispose 的释放约定一致。
    static AtlasLoader* create(spAtlas* atlas, const char* skeletonFile)
    {
        auto* self = NEW(AtlasLoader);
        _spAttachmentLoader_init(self, dispose, createAttachment, nullptr, nullptr);
        self->m_atlas    = atlas;
        self->m_delegate = SUPER(spAtlasAttachmentLoader_create(atlas));
        MALLOC_STR(self->m_skeletonFile, skeletonFile);
        return self;
    }

    const Spine34MissingRegion* missingRegions() const { return m_missing; }

private:
    // 有效资源完全委托原生 atlas loader；只有 region 查找失败时才保留空渲染对象。
    static spAttachment* createAttachment(spAttachmentLoader* loader,
                                          spSkin* skin,
                                          spAttachmentType type,
                                          const char* name,
                                          const char* path) noexcept
    {
        auto* self = static_cast<AtlasLoader*>(loader);
        const char* typeName = nullptr;
        switch (type)
        {
        case SP_ATTACHMENT_REGION:
            typeName = "REGION";
            break;
        case SP_ATTACHMENT_MESH:
            typeName = "MESH";
            break;
        case SP_ATTACHMENT_LINKED_MESH:
            typeName = "LINKED_MESH";
            break;
        case SP_ATTACHMENT_BOUNDING_BOX:
        case SP_ATTACHMENT_PATH:
            break;
        }
        if (typeName && !spAtlas_findRegion(self->m_atlas, path))
        {
            auto* missing = NEW(Spine34MissingRegion);
            missing->skeletonFile = self->m_skeletonFile;
            MALLOC_STR(missing->skin, skin->name);
            MALLOC_STR(missing->attachment, name);
            MALLOC_STR(missing->path, path);
            missing->type   = typeName;
            missing->next   = self->m_missing;
            self->m_missing = missing;

            if (type == SP_ATTACHMENT_REGION)
            {
                auto* region = spRegionAttachment_create(name);
                // reader 仍会计算几何偏移；单位区域避免缺图导致除零和非有限顶点。
                region->regionWidth = region->regionOriginalWidth = 1;
                region->regionHeight = region->regionOriginalHeight = 1;
                return SUPER(region);
            }
            return SUPER(SUPER(spMeshAttachment_create(name)));
        }

        auto* attachment = spAttachmentLoader_createAttachment(self->m_delegate, skin, type, name, path);
        if (!attachment && self->m_delegate->error1)
            _spAttachmentLoader_setError(loader, self->m_delegate->error1, self->m_delegate->error2);
        return attachment;
    }

    // attachment 不持有纯解析 loader；其诊断与委托 loader 可独立释放。
    static void dispose(spAttachmentLoader* loader) noexcept
    {
        auto* self = static_cast<AtlasLoader*>(loader);
        while (self->m_missing)
        {
            auto* missing = self->m_missing;
            self->m_missing = missing->next;
            FREE(missing->skin);
            FREE(missing->attachment);
            FREE(missing->path);
            FREE(missing);
        }
        FREE(self->m_skeletonFile);
        spAttachmentLoader_dispose(self->m_delegate);
        _spAttachmentLoader_deinit(loader);
    }

    spAtlas* m_atlas;                   // 非持有，用于区分缺图与其他 reader 错误。
    spAttachmentLoader* m_delegate;     // 原生正常资源创建路径。
    char* m_skeletonFile;               // 诊断使用的资源路径副本。
    Spine34MissingRegion* m_missing;    // 每次 attachment 创建至多记录一次。
};

}  // namespace

spAttachmentLoader* createSpine34AtlasLoader(spAtlas* atlas, const char* skeletonFile)
{
    return AtlasLoader::create(atlas, skeletonFile);
}

const Spine34MissingRegion* spine34MissingRegions(const spAttachmentLoader* loader)
{
    return static_cast<const AtlasLoader*>(loader)->missingRegions();
}

}  // namespace mugen

#endif
