#include "AttachmentVertices.h"

USING_NS_AX;

namespace spine34
{

AttachmentVertices::AttachmentVertices(Texture2D* texture, int verticesCount, unsigned short* triangles,
                                       int trianglesCount)
{
    _texture = texture;
    if (_texture)
        _texture->retain();

    _triangles             = new TrianglesCommand::Triangles();
    _triangles->verts      = new V3F_C4B_T2F[verticesCount];
    _triangles->vertCount  = verticesCount;
    _triangles->indices    = triangles;
    _triangles->indexCount = trianglesCount;
}

AttachmentVertices::~AttachmentVertices()
{
    delete[] _triangles->verts;
    delete _triangles;
    if (_texture)
        _texture->release();
}

}  // namespace spine34
