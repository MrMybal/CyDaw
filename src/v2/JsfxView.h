#include <cydaw/base/FileDialog.h>
#include <cydaw/base/File.h>
#pragma once
#include "SourceEditor.h"
#include "Studio.h"
#include "UiState.h"
namespace cydaw::v2
{
class JsfxView final
{
  public:
    JsfxView(Studio &, UiState &);
    ~JsfxView();
    void draw();
    cydaw::base::Value command(const cydaw::base::Value &);
    static bool askBeforeQuit(const std::function<void()> &next);
    // Asks about this one's script when it is not saved, then does `next` (which
    // must not take the editor away at once: it is still drawing). False when
    // there is nothing to ask.
    bool askBeforeClosing(std::function<void()> next);
    [[nodiscard]] bool unsaved() const { return changed_; }
    // Whether a script being written anywhere is not saved.
    static bool anyUnsaved();
    static void drawQuitPrompts();

  private:
    class Compiler;
    SourceEditor sourceEditor_;
    Studio &studio_;
    UiState &state_;
    std::unique_ptr<Compiler> compiler_;
    std::unique_ptr<cydaw::base::FileDialog> chooser_;
    cydaw::base::File file_;
    std::vector<char> code_;
    bool changed_{}, applyAfterCompile_{}, insertAfterCompile_{};
    cydaw::base::Text status_;
    bool error_{};
    std::function<void()> pending_;
    bool quitting_{};
    int drawnFrame_{-1};
    void load(const cydaw::base::File &);
    void fresh();
    bool save();
    void choose(bool saving);
    void compile(bool apply, bool insert = false);
    void poll();
    void request(std::function<void()>);
    // Its window closed: what was not kept is really dropped.
    void hide();
};
} // namespace cydaw::v2
