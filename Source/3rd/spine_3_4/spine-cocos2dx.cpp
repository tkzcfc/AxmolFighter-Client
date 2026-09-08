#include "spine-cocos2dx.h"
#include "extension.h"

USING_NS_AX;

int g_iAtlasAsync = 0;

namespace
{
ax::backend::SamplerAddressMode wrap(spAtlasWrap wrap)
{
    return wrap == SP_ATLAS_CLAMPTOEDGE ? backend::SamplerAddressMode::CLAMP_TO_EDGE
                                        : backend::SamplerAddressMode::REPEAT;
}

ax::backend::SamplerFilter filter(spAtlasFilter filter)
{
    switch (filter)
    {
    case SP_ATLAS_UNKNOWN_FILTER:
        break;
    case SP_ATLAS_NEAREST:
        return backend::SamplerFilter::NEAREST;
    case SP_ATLAS_LINEAR:
        return backend::SamplerFilter::LINEAR;
    case SP_ATLAS_MIPMAP:
        return backend::SamplerFilter::LINEAR;
    case SP_ATLAS_MIPMAP_NEAREST_NEAREST:
        return backend::SamplerFilter::NEAREST;
    case SP_ATLAS_MIPMAP_LINEAR_NEAREST:
        return backend::SamplerFilter::NEAREST;
    case SP_ATLAS_MIPMAP_NEAREST_LINEAR:
        return backend::SamplerFilter::LINEAR;
    case SP_ATLAS_MIPMAP_LINEAR_LINEAR:
        return backend::SamplerFilter::LINEAR;
    }
    return backend::SamplerFilter::LINEAR;
}
}  // namespace

void _spAtlasPage_createTexture(spAtlasPage* self, const char* path)
{
    MALLOC_STR(self->path, path);

    const std::function<void(Texture2D*)>& callback = [self](Texture2D* texture) {
        AXASSERT(texture != nullptr, "Invalid image");
        if (!texture)
            return;
        texture->retain();

        if (SP_ATLAS_MIPMAP_LINEAR_LINEAR == self->minFilter && SP_ATLAS_MIPMAP_LINEAR_LINEAR == self->magFilter)
            texture->generateMipmap();

        Texture2D::TexParams textureParams(filter(self->minFilter), filter(self->magFilter), wrap(self->uWrap),
                                           wrap(self->vWrap));
        texture->setTexParameters(textureParams);

        self->rendererObject = texture;
        self->width          = texture->getPixelsWide();
        self->height         = texture->getPixelsHigh();
    };

    if (0 == g_iAtlasAsync)
    {
        Texture2D* texture = Director::getInstance()->getTextureCache()->addImage(path);
        if (texture)
            callback(texture);
    }
    else
    {
        Director::getInstance()->getTextureCache()->addImageAsync(path, callback);
        g_iAtlasAsync = 0;
    }
}

void _spAtlasPage_disposeTexture(spAtlasPage* self)
{
    Texture2D* texture = ((Texture2D*)self->rendererObject);
    if (nullptr == texture)
    {
        Director::getInstance()->getTextureCache()->unbindImageAsync(self->path);
    }
    else
    {
        texture->release();
    }
    FREE(self->path);
}

char* _spUtil_readFile(const char* path, int* length)
{
    Data data = FileUtils::getInstance()->getDataFromFile(FileUtils::getInstance()->fullPathForFilename(path));
    if (data.isNull())
        return nullptr;

    ssize_t tmpLen = 0;
    char* ret      = (char*)data.takeBuffer(&tmpLen);
    *length        = static_cast<int>(tmpLen);
    return ret;
}
