#include "EditorRenderer.h"

#include "DocumentController.h"

namespace hvda::plugin
{
HvdaEditorRenderer::~HvdaEditorRenderer()
{
    owner_.core().setAuditionOriginal(false); // never leave the document stuck on "original"
}

void HvdaEditorRenderer::setAuditionOriginal(bool on) noexcept
{
    owner_.core().setAuditionOriginal(on);
}

bool HvdaEditorRenderer::auditionOriginal() const noexcept
{
    return owner_.core().auditionOriginal();
}
} // namespace hvda::plugin
