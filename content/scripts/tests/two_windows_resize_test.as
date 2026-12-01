void main()
{
    g_window_manager.CreateWindow(1280, 720, "Lucus Engine 2 - Two Windows Resize Test");
    g_window_manager.CreateWindow(800, 600, "Lucus Engine 2 - Resized");

    g_window_manager.ResizeWindow(0, 960, 540);
    g_window_manager.ResizeWindow(1, 640, 800);

    Scene@ scene = Scene::load("content/assets/geometry/scene.gltf");
    g_renderer.SetCurrentScene(scene);
}
