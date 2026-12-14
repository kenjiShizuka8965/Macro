#pragma once
// System clipboard (a service the platform module provides). On the web and in terminals reading is asynchronous:
// the browser / terminal delivers pasted text as a PasteEvent instead (Ctrl+V still works the same for users).
#include <string>
#include <string_view>

namespace macro {

/// Text pasted by the platform itself (browser paste event, terminal bracketed paste).
struct PasteEvent { std::string text; };

class IClipboard {
public:
    virtual ~IClipboard() = default;
    virtual std::string GetText() = 0;
    virtual void SetText(std::string_view text) = 0;
    /// False where GetText cannot see the system clipboard (web, terminals): paste arrives as a PasteEvent.
    virtual bool CanRead() const { return true; }
};

/// A clipboard inside the process only (tests, headless, fallback).
class LocalClipboard final : public IClipboard {
public:
    std::string GetText() override { return m_text; }
    void SetText(std::string_view text) override { m_text = std::string(text); }

private:
    std::string m_text;
};

} // namespace macro
