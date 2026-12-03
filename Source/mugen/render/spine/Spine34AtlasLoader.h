#pragma once

#if MG_SPINE_USE_3_4

#    include "spine_3_4/Atlas.h"
#    include "spine_3_4/AttachmentLoader.h"

namespace mugen
{

// 缺图诊断由 loader 持有，解析结束后统一记录，避免从 C 回调抛出异常。
struct Spine34MissingRegion
{
    const char* skeletonFile;    // 骨骼资源路径。
    const char* skin;            // 所属皮肤。
    const char* attachment;      // attachment 名称。
    const char* path;            // 缺失的 atlas region 路径。
    const char* type;            // 原始 attachment 类型，保留 linked mesh 区别。
    Spine34MissingRegion* next;  // 下一条缺图诊断。
};

// 不创建纹理或渲染对象；atlas 仍由调用方持有。
spAttachmentLoader* createSpine34AtlasLoader(spAtlas* atlas, const char* skeletonFile);

// 返回本次解析收集的诊断，生命周期与 loader 一致。
const Spine34MissingRegion* spine34MissingRegions(const spAttachmentLoader* loader);

}  // namespace mugen

#endif
