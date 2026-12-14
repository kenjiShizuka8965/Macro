// macOS file dialogs: NSOpenPanel / NSSavePanel run modally. Compiled without ARC (like GameControllerBackend.mm);
// panels are autoreleased and drained by the platform module's per-frame pool. UNTESTED here (no Mac in CI).
#import <AppKit/AppKit.h>
#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>
#include <string>
#include <vector>
#include "macro/platform/IFileDialogs.hpp"

namespace macro {

namespace {

NSArray<UTType*>* Types(const std::vector<FileFilter>& filters) {
    NSMutableArray<UTType*>* types = [NSMutableArray array];
    for (const FileFilter& f : filters) {
        for (const std::string& e : f.extensions) {
            if (UTType* t = [UTType typeWithFilenameExtension:[NSString stringWithUTF8String:e.c_str()]]) { [types addObject:t]; }
        }
    }
    return types;
}

ChosenFile FromUrl(NSURL* url) {
    const char* path = url.fileSystemRepresentation;
    std::string p = path ? path : "";
    return {p.substr(p.find_last_of('/') + 1), p, {}};
}

class MacFileDialogs final : public IFileDialogBackend {
public:
    bool Available() const override { return NSApp != nil; }

    void Open(const OpenFileOptions& o, std::function<void(std::vector<ChosenFile>)> done) override {
        std::vector<ChosenFile> chosen;
        @autoreleasepool {
            NSOpenPanel* panel = [NSOpenPanel openPanel];
            panel.message = [NSString stringWithUTF8String:o.title.c_str()];
            panel.canChooseFiles = YES;
            panel.canChooseDirectories = NO;
            panel.allowsMultipleSelection = o.multiple ? YES : NO;
            if (NSArray<UTType*>* types = Types(o.filters); types.count > 0) { panel.allowedContentTypes = types; }
            if ([panel runModal] == NSModalResponseOK) {
                for (NSURL* url in panel.URLs) { chosen.push_back(FromUrl(url)); }
            }
        }
        done(std::move(chosen));
    }

    void Save(const SaveFileOptions& o, std::function<void(std::optional<ChosenFile>)> done) override {
        std::optional<ChosenFile> chosen;
        @autoreleasepool {
            NSSavePanel* panel = [NSSavePanel savePanel];
            panel.message = [NSString stringWithUTF8String:o.title.c_str()];
            if (!o.suggestedName.empty()) { panel.nameFieldStringValue = [NSString stringWithUTF8String:o.suggestedName.c_str()]; }
            if (NSArray<UTType*>* types = Types(o.filters); types.count > 0) { panel.allowedContentTypes = types; }
            if ([panel runModal] == NSModalResponseOK && panel.URL) { chosen = FromUrl(panel.URL); }
        }
        done(std::move(chosen));
    }
};

} // namespace

std::unique_ptr<IFileDialogBackend> CreateDefaultFileDialogBackend() { return std::make_unique<MacFileDialogs>(); }

} // namespace macro
