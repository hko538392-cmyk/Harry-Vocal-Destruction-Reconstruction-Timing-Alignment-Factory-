#include <hvda/plugin/AraShellAdapter.h>

namespace hvda::plugin
{
// ---------------------------------------------------------------------------------------------
// sources

void AraShellAdapter::registerSource(Key source, const SourceDesc& desc, bool accessEnabled, const ReaderFactory& reader)
{
    sources_[source] = {desc.persistentId, desc};
    core_.sourceCreated(desc);
    if (accessEnabled && reader)
        core_.sampleAccessChanged(desc.persistentId, true, reader());
}

void AraShellAdapter::sourcePropertiesUpdated(Key source, const SourceDesc& desc, bool accessEnabled, const ReaderFactory& reader)
{
    auto it = sources_.find(source);
    if (it == sources_.end())
    {
        registerSource(source, desc, accessEnabled, reader);
        return;
    }
    SourceRec& rec = it->second;
    if (desc.persistentId != rec.id && core_.rekeySource(rec.id, desc.persistentId))
    {
        // Modifications keep their records; only the source's id moved.
        rec.id = desc.persistentId;
    }
    const bool formatChanged = desc.sampleRate != rec.desc.sampleRate || desc.channels != rec.desc.channels
                               || desc.length != rec.desc.length;
    SourceDesc stored = desc;
    stored.persistentId = rec.id;
    rec.desc = stored;
    if (!formatChanged)
        return; // name / colour / other properties: nothing to re-read, playback continues
    core_.sourceCreated(stored); // new description first, so the re-read uses it
    core_.sourceContentChanged(rec.id);
}

void AraShellAdapter::sourceAdded(Key source, const SourceDesc& desc, bool accessEnabled, const ReaderFactory& reader)
{
    if (sources_.count(source) == 0)
        registerSource(source, desc, accessEnabled, reader);
}

void AraShellAdapter::sourceWillDestroy(Key source)
{
    auto it = sources_.find(source);
    if (it == sources_.end())
        return;
    core_.sourceDestroyed(it->second.id);
    sources_.erase(it);
}

void AraShellAdapter::sourceAccessWillDisable(Key source)
{
    auto it = sources_.find(source);
    if (it != sources_.end())
        core_.sampleAccessChanged(it->second.id, false, nullptr);
}

void AraShellAdapter::sourceAccessEnabled(Key source, const ReaderFactory& reader)
{
    auto it = sources_.find(source);
    if (it != sources_.end() && reader)
        core_.sampleAccessChanged(it->second.id, true, reader());
}

void AraShellAdapter::sourceSamplesChanged(Key source, bool accessEnabled, const ReaderFactory& reader)
{
    auto it = sources_.find(source);
    if (it == sources_.end())
        return;
    core_.sourceContentChanged(it->second.id); // re-requested as soon as access allows
    if (accessEnabled && reader)
        core_.sampleAccessChanged(it->second.id, true, reader());
}

std::string AraShellAdapter::sourceId(Key source) const
{
    auto it = sources_.find(source);
    return it != sources_.end() ? it->second.id : std::string();
}

// ---------------------------------------------------------------------------------------------
// modifications

void AraShellAdapter::modificationCreated(Key mod, Key source, Key cloneOf)
{
    ModRec rec;
    rec.source = source;
    if (cloneOf != nullptr)
    {
        auto o = mods_.find(cloneOf);
        if (o != mods_.end() && !o->second.id.empty())
            rec.clonedFrom = o->second.id;
    }
    mods_[mod] = std::move(rec);
}

void AraShellAdapter::registerOrRekeyMod(Key mod, const std::string& persistentId)
{
    auto it = mods_.find(mod);
    if (it == mods_.end() || persistentId.empty())
        return;
    ModRec& rec = it->second;
    if (rec.id.empty())
    {
        const std::string src = sourceId(rec.source);
        if (src.empty())
            return; // source unknown (cannot happen in a valid ARA graph): registered on a later callback
        rec.id = persistentId;
        rec.handle = core_.modificationCreated(rec.id, src, rec.clonedFrom);
        return;
    }
    if (persistentId != rec.id && core_.rekeyModification(rec.id, persistentId))
        rec.id = persistentId;
}

void AraShellAdapter::modificationPropertiesUpdated(Key mod, const std::string& persistentId)
{
    registerOrRekeyMod(mod, persistentId);
}

void AraShellAdapter::modificationAdded(Key mod, const std::string& persistentId)
{
    registerOrRekeyMod(mod, persistentId);
}

void AraShellAdapter::modificationWillDestroy(Key mod)
{
    auto it = mods_.find(mod);
    if (it == mods_.end())
        return;
    if (!it->second.id.empty())
        core_.modificationDestroyed(it->second.id);
    mods_.erase(it);
}

std::string AraShellAdapter::modificationId(Key mod) const
{
    auto it = mods_.find(mod);
    return it != mods_.end() ? it->second.id : std::string();
}

std::shared_ptr<ModHandle> AraShellAdapter::handle(Key mod) const
{
    auto it = mods_.find(mod);
    return it != mods_.end() ? it->second.handle : nullptr;
}
} // namespace hvda::plugin
