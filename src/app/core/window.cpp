#include "core/window.hpp"

#include <stdexcept>

namespace core {

Window::Window(int width, int height, const char* title) {
  if (glfwInit() != GLFW_TRUE) {
    throw std::runtime_error("Failed to initialize GLFW");
  }

  glfwWindowHint(GLFW_CLIENT_API, GLFW_NO_API);
#ifdef GLFW_X11_CLASS_NAME
  glfwWindowHintString(GLFW_X11_CLASS_NAME, "flux");
#endif
#ifdef GLFW_X11_INSTANCE_NAME
  glfwWindowHintString(GLFW_X11_INSTANCE_NAME, "flux");
#endif
#ifdef GLFW_WAYLAND_APP_ID
  glfwWindowHintString(GLFW_WAYLAND_APP_ID, "flux");
#endif

  window_ = glfwCreateWindow(width, height, title, nullptr, nullptr);
  if (window_ == nullptr) {
    glfwTerminate();
    throw std::runtime_error("Failed to create a window");
  }

  glfwSetWindowSizeLimits(window_, 640, 480, GLFW_DONT_CARE, GLFW_DONT_CARE);
}

Window::~Window() {
  if (window_ != nullptr) {
    glfwDestroyWindow(window_);
  }
  glfwTerminate();
}

bool Window::shouldClose() const {
  return glfwWindowShouldClose(window_) == GLFW_TRUE;
}

void Window::pollEvents() const {
  glfwPollEvents();
}

void Window::getFramebufferSize(int& width, int& height) const {
  glfwGetFramebufferSize(window_, &width, &height);
}

GLFWwindow* Window::nativeHandle() const {
  return window_;
}

}  // namespace core
