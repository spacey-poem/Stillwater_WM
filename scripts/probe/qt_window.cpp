// A Qt 6 window with a button and a text field's worth of nothing, for core_again.py: this machine has Qt's libraries but not its headers,
// so the few functions are named as the libraries have them (Itanium mangling; stable, as Qt 6 keeps its ABI).
//   qt_window TITLE
extern "C" {
void app_new(void *self, int &argc, char **argv, int flags) __asm__("_ZN12QApplicationC1ERiPPci");
int app_exec() __asm__("_ZN12QApplication4execEv");
void widget_new(void *self, void *parent, int flags) __asm__("_ZN7QWidgetC1EPS_6QFlagsIN2Qt10WindowTypeEE");
void widget_show(void *self) __asm__("_ZN7QWidget4showEv");
void widget_resize(void *self, const int (&size)[2]) __asm__("_ZN7QWidget6resizeERK5QSize");
}
int main(int argc, char **argv) {
    alignas(16) static char app[1024], w[1024];  // (each is a few pointers)
    app_new(app, argc, argv, 0x060000);
    widget_new(w, nullptr, 0);
    const int size[2] = {400, 300};
    widget_resize(w, size);
    widget_show(w);
    return app_exec();
}
