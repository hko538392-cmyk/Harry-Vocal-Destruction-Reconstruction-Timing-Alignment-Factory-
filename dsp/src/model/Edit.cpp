#include <hvda/model/Edit.h>

#include <algorithm>
#include <cstring>

namespace hvda
{
namespace
{
void putU(std::vector<uint8_t>& out, uint64_t v, int bytes)
{
    for (int i = 0; i < bytes; ++i)
        out.push_back(static_cast<uint8_t>(v >> (8 * i)));
}
void putF(std::vector<uint8_t>& out, float f)
{
    uint32_t bits;
    std::memcpy(&bits, &f, 4);
    putU(out, bits, 4);
}
uint64_t getU(const uint8_t* p, int bytes)
{
    uint64_t v = 0;
    for (int i = 0; i < bytes; ++i)
        v |= static_cast<uint64_t>(p[i]) << (8 * i);
    return v;
}
float getF(const uint8_t* p)
{
    const uint32_t bits = static_cast<uint32_t>(getU(p, 4));
    float f;
    std::memcpy(&f, &bits, 4);
    return f;
}
int64_t overlap(const SampleRange& a, const SampleRange& b)
{
    return std::max<int64_t>(0, std::min(a.end, b.end) - std::max(a.start, b.start));
}
} // namespace

std::vector<uint8_t> encodeSetNote(const NoteEdit& e)
{
    std::vector<uint8_t> out;
    out.reserve(kSetNotePayloadSize);
    out.push_back(kSetNotePayloadVersion);
    putU(out, static_cast<uint64_t>(e.anchor.start), 8);
    putU(out, static_cast<uint64_t>(e.anchor.end), 8);
    putF(out, e.pitchCents);
    putF(out, e.drift);
    putF(out, e.modulation);
    putF(out, e.formantSemis);
    putF(out, e.gainDb);
    putU(out, static_cast<uint64_t>(e.timeOffset), 8);
    return out;
}

std::optional<NoteEdit> decodeSetNote(const std::vector<uint8_t>& p)
{
    if (p.size() != kSetNotePayloadSize || p[0] != kSetNotePayloadVersion)
        return std::nullopt;
    const uint8_t* d = p.data() + 1;
    NoteEdit e;
    e.anchor.start = static_cast<int64_t>(getU(d, 8));
    e.anchor.end = static_cast<int64_t>(getU(d + 8, 8));
    e.pitchCents = getF(d + 16);
    e.drift = getF(d + 20);
    e.modulation = getF(d + 24);
    e.formantSemis = getF(d + 28);
    e.gainDb = getF(d + 32);
    e.timeOffset = static_cast<int64_t>(getU(d + 36, 8));
    return e;
}

uint64_t EditList::append(EditOp op)
{
    op.seq = ++lastSeq_;
    ops_.push_back(std::move(op));
    redo_.clear();
    ++revision_;
    return lastSeq_;
}

bool EditList::undo()
{
    if (ops_.empty())
        return false;
    redo_.push_back(std::move(ops_.back()));
    ops_.pop_back();
    ++revision_;
    return true;
}

bool EditList::redo()
{
    if (redo_.empty())
        return false;
    ops_.push_back(std::move(redo_.back()));
    redo_.pop_back();
    ++revision_;
    return true;
}

std::vector<EditOp> EditList::diffSince(uint64_t seq) const
{
    std::vector<EditOp> out;
    for (const auto& op : ops_)
        if (op.seq > seq)
            out.push_back(op);
    return out;
}

NoteEditStore NoteEditStore::fromEditList(const EditList& list)
{
    NoteEditStore s;
    for (const auto& op : list.ops())
        if (op.type == OpType::SetNote)
            if (auto e = decodeSetNote(op.payload))
                s.set(*e);
    return s;
}

void NoteEditStore::set(const NoteEdit& edit)
{
    for (auto& b : edits_)
        if (b.edit.anchor == edit.anchor)
        {
            b = {edit, true};
            return;
        }
    edits_.push_back({edit, true});
}

std::size_t NoteEditStore::unboundCount() const
{
    return static_cast<std::size_t>(std::count_if(edits_.begin(), edits_.end(), [](const BoundNoteEdit& b) { return !b.bound; }));
}

void NoteEditStore::rebind(const std::vector<CrudeNote>& notes)
{
    for (auto& b : edits_)
    {
        const int64_t len = b.edit.anchor.end - b.edit.anchor.start;
        const CrudeNote* best = nullptr;
        int64_t bestOverlap = 0;
        if (len > 0)
            for (const auto& n : notes)
            {
                const int64_t o = overlap(b.edit.anchor, n.range);
                if (2 * o >= len && o > bestOverlap)
                {
                    best = &n;
                    bestOverlap = o;
                }
            }
        if (best)
        {
            b.edit.anchor = best->range;
            b.bound = true;
        }
        else
            b.bound = false;
    }
}
} // namespace hvda
