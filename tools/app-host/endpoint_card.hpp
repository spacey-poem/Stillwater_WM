// The card that asks the person for the address of a server an app connects to (sockets.ask; docs/plugins.md "Sockets"). The app
// never sees what is typed, only that there is an address, which it may ask for. Servers that say on the local network that they are
// there are listed (manifest "find"); the app isn't told of those either.
#pragma once

#include "host_window.hpp"
#include "net/client.hpp"
#include "plugins/package.hpp"
#include "ui/kit/controls.hpp"

namespace swapp {

class EndpointCard : public HostWindow {
public:
    // `current`: the address it has ("" none). done() gets "host:port" (plugins::parseAddress).
    EndpointCard(Display &d, const stillwater::ui::Theme &theme, const std::string &appName, const stillwater::plugins::EndpointDecl &e,
                 const std::string &current, std::unique_ptr<stillwater::net::Search> search);
    const std::string &endpoint() const { return e_.id; }
    std::function<std::string()> paste;  // the clipboard's text, for Ctrl+V
    void scroll(double dy) override;
    int fd() const override { return search_ ? search_->fd() : -1; }
    void readable() override;

private:
    void paint() override;
    void key(uint32_t sym, uint32_t mods, const std::string &utf8) override;
    void replaceText(const std::string &text) override;
    void act(const stillwater::ui::kit::Event &e) override;
    void submit();
    void pick(size_t i);
    float listMax() const;

    std::string appName_;
    stillwater::plugins::EndpointDecl e_;
    stillwater::ui::kit::LineEdit field_;
    std::string error_;
    std::unique_ptr<stillwater::net::Search> search_;  // nullptr: it isn't one to be found
    std::vector<stillwater::net::Found> found_;
    float scroll_ = 0;
};

}  // namespace swapp
