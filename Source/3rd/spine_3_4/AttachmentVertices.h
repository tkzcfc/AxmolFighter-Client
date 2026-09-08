#ifndef SPINE_ATTACHMENTVERTICES_H_
#define SPINE_ATTACHMENTVERTICES_H_

#include "axmol.h"

namespace spine34
{

class AttachmentVertices
{
public:
    AttachmentVertices(ax::Texture2D* texture, int verticesCount, unsigned short* triangles, int trianglesCount);
    virtual ~AttachmentVertices();

    ax::Texture2D* _texture;
    ax::TrianglesCommand::Triangles* _triangles;
};

}  // namespace spine34

#endif /* SPINE_ATTACHMENTVERTICES_H_ */
