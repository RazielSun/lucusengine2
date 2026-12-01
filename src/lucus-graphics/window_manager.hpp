#pragma once

#include "pch.hpp"

#include "singleton.hpp"

#include "window.hpp"
#include "render_types.hpp"

namespace lucus
{
    class window_manager : public singleton<window_manager>
    {
    public:
        window_manager();
        ~window_manager();

        void createWindow(int width, int height, const std::string& title);
        void resizeWindow(int index, int width, int height);

        window_handle getMainWindow() const;
        window* getWindow(const window_handle& handle) const;

    private:
        window_handle _mainWindow;
        std::vector<std::unique_ptr<window>> _windows;
    };
}