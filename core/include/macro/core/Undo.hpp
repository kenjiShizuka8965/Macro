#pragma once
// Undo / redo for tools. A command is a pair of actions; edits that continue (a slider dragged, a gizmo moved) share
// a merge key so the whole gesture is one step.
//
//   undo.Push({"Move Player", [=] { Apply(before); }, [=] { Apply(after); }}); // already done: Push stores it
//   undo.Undo(); undo.Redo();
//   undo.Push(reflect::EditCommand(world, e, *type, before, after));           // component bytes, see below
#include <cstdint>
#include <cstring>
#include <functional>
#include <string>
#include <vector>
#include "macro/core/Ecs.hpp"
#include "macro/core/Reflect.hpp"

namespace macro {

class UndoStack {
public:
    struct Command {
        std::string label;
        std::function<void()> undo, redo;
        std::uint64_t mergeKey = 0;   ///< non-zero: a later command with the same key replaces this one's redo
    };
    explicit UndoStack(std::size_t limit = 500) : m_limit(limit) {}

    /// Records an edit that has already been applied.
    void Push(Command c) {
        ++m_version;
        m_redo.clear();
        if (c.mergeKey && !m_undo.empty() && m_undo.back().mergeKey == c.mergeKey) {
            m_undo.back().redo = std::move(c.redo); // keep the oldest undo: the gesture undoes as a whole
            return;
        }
        m_undo.push_back(std::move(c));
        if (m_undo.size() > m_limit) { m_undo.erase(m_undo.begin()); }
    }
    /// Ends merging (the next command with the same key starts a new step): call when a gesture ends.
    void Seal() { if (!m_undo.empty()) { m_undo.back().mergeKey = 0; } }
    bool Undo() {
        if (m_undo.empty()) { return false; }
        ++m_version;
        Command c = std::move(m_undo.back());
        m_undo.pop_back();
        if (c.undo) { c.undo(); }
        c.mergeKey = 0;
        m_redo.push_back(std::move(c));
        return true;
    }
    bool Redo() {
        if (m_redo.empty()) { return false; }
        ++m_version;
        Command c = std::move(m_redo.back());
        m_redo.pop_back();
        if (c.redo) { c.redo(); }
        m_undo.push_back(std::move(c));
        return true;
    }
    bool CanUndo() const { return !m_undo.empty(); }
    bool CanRedo() const { return !m_redo.empty(); }
    const std::string& UndoLabel() const { static const std::string none; return m_undo.empty() ? none : m_undo.back().label; }
    const std::string& RedoLabel() const { static const std::string none; return m_redo.empty() ? none : m_redo.back().label; }
    void Clear() { m_undo.clear(), m_redo.clear(), ++m_version; }
    /// Changes with every push / undo / redo / clear: views derived from the edited data can tell they are stale.
    std::uint64_t Version() const { return m_version; }

private:
    std::vector<Command> m_undo, m_redo;
    std::uint64_t m_version = 0;
    std::size_t m_limit;
};

namespace reflect {
/// An edit of one component's value (bytes before -> after). Undo / redo write the bytes back if the entity lives.
inline UndoStack::Command EditCommand(World& world, Entity e, const TypeInfo& type, std::vector<std::uint8_t> before,
                                      std::vector<std::uint8_t> after, std::uint64_t mergeKey = 0) {
    auto write = [&world, e, &type](const std::vector<std::uint8_t>& bytes) {
        if (!world.IsAlive(e) || !type.emplace) { return; }
        std::memcpy(type.emplace(world, e), bytes.data(), type.size);
    };
    return {"Edit " + std::string(type.name), [write, before] { write(before); }, [write, after] { write(after); }, mergeKey};
}
} // namespace reflect

} // namespace macro
