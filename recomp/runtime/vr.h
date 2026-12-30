/* Included by gpu.c only, in place. */
/* VR test (experiment, 2026-12-29, off by default: opt.vr, F1 > Debug, ini [video] vr_test, RUGRATS_VR). No headset: the picture of the native
   renderer drawn twice, once per eye, side by side in the window, with a head turned by the number pad or by itself. It shows what a
   real VR mode would have to deal with. GPU (native) on D3D11 only; gpu_d3d11.c draws, hooks.c vr_wide opens up the culling.
   What is 3D (rooms, objects, characters, glass, shadows, sprites) is moved per eye by vr_eye; the sky turns but has no distance;
   the HUD and all other 2D is a plane in front of the head.
   Tests: RUGRATS_VRYAW / RUGRATS_VRPITCH = a fixed head (degrees, right / up), RUGRATS_VRIPD = between the eyes (camera units, a room
   block is 1024), RUGRATS_VRHUD = how far away the 2D is, RUGRATS_VRZOOM = 0.5: twice as wide a view, RUGRATS_VRCULL=0 = the game's culling,
   RUGRATS_VRSHOT=<n>: every n-th picture as shots\eNNNNN.bmp */
#include <math.h>
uint32_t hooks_frame(void);
float hw_pj[4];                            /* the projection of the next native piece (hw_*_add): centre x, y in video memory, scale x, y */
static double vr_yaw, vr_pitch, vr_ipd = 48, vr_hud_z = 1500, vr_zoom = 1;
static int vr_dx, vr_dy, vr_fixed;
static double vr_dn[3] = { 0, 1, 0 };      /* down in the world, seen by the game's camera */
void vr_down(double x, double y, double z) {   /* hooks.c rt_hook_8001f0ac */
    const double l = sqrt(x * x + y * y + z * z);
    if (l > 0) { vr_dn[0] = x / l; vr_dn[1] = y / l; vr_dn[2] = z / l; }
}
int vr_want(void) {
#ifdef PLAT_D3D11
    return opt.vr && opt.renderer && opt.native_rooms;
#else
    return 0;
#endif
}
void vr_look(int dx, int dy, int reset) {  /* host: the keys held now */
    vr_dx = dx; vr_dy = dy;
    if (reset) vr_yaw = vr_pitch = 0;
}
void vr_frame(void) {                      /* after each picture shown: the head for the next one */
    static int init;
    static uint32_t last;
    const uint32_t now = hooks_frame();    /* 60 a second */
    double dt = (double)(int32_t)(now - last) / 60;
    const char *e;
    last = now;
    if (!init) {
        init = 1;
        if ((e = getenv("RUGRATS_VRYAW"))) { vr_yaw = atof(e); vr_fixed = 1; }
        if ((e = getenv("RUGRATS_VRPITCH"))) { vr_pitch = atof(e); vr_fixed = 1; }
        if ((e = getenv("RUGRATS_VRIPD"))) vr_ipd = atof(e);
        if ((e = getenv("RUGRATS_VRHUD")) && atof(e) > 0) vr_hud_z = atof(e);
        if ((e = getenv("RUGRATS_VRZOOM")) && atof(e) > 0) vr_zoom = atof(e);
    }
    if (vr_fixed) return;
    if (dt < 0 || dt > 0.1) dt = 0.1;
    if (opt.vr == 2) {                     /* by itself: 45 degrees to both sides in 10 s, a little up and down */
        const double t = (double)now / 60;
        vr_yaw = 45 * sin(t * 0.6283); vr_pitch = 12 * sin(t * 0.41);
        return;
    }
    vr_yaw += 90 * dt * vr_dx; vr_pitch += 60 * dt * vr_dy;
    if (vr_yaw > 180) vr_yaw -= 360; if (vr_yaw < -180) vr_yaw += 360;
    if (vr_pitch > 80) vr_pitch = 80; if (vr_pitch < -80) vr_pitch = -80;
}
/* The matrix m of a native piece (rows x * w, y * w, w; the first two times s = hi-res) for one eye (0 left, 1 right). Its rows are taken apart
   into camera space with the projection pj, turned (sideways about the world's upright, or the floor would tip over: the game's camera
   mostly looks down a little), moved and put together again. far: no distance (the sky), turned only */
void vr_eye(int eye, int far, const float pj[4], double s, const float m[12], float out[12]) {
    const double d = 3.14159265358979 / 180, cy = cos(vr_yaw * d), sy = sin(vr_yaw * d), cp = cos(vr_pitch * d), sp = sin(vr_pitch * d);
    if (!(pj[2] > 0) || !(pj[3] > 0)) { memcpy(out, m, 12 * sizeof *m); return; }
    for (int j = 0; j < 4; j++) {
        const double z = m[8 + j], x = (m[j] / s - pj[0] * z) / pj[2], y = (m[4 + j] / s - pj[1] * z) / pj[3];
        const double *u = vr_dn, dot = (1 - cy) * (u[0] * x + u[1] * y + u[2] * z);
        double X = cy * x - sy * (u[1] * z - u[2] * y) + u[0] * dot;
        const double Y0 = cy * y - sy * (u[2] * x - u[0] * z) + u[1] * dot, Z0 = cy * z - sy * (u[0] * y - u[1] * x) + u[2] * dot;
        const double Y = cp * Y0 + sp * Z0, Z = cp * Z0 - sp * Y0;
        if (j == 3 && !far) X += eye ? -vr_ipd / 2 : vr_ipd / 2;
        out[j] = (float)(s * (pj[2] * vr_zoom * X + pj[0] * Z));
        out[4 + j] = (float)(s * (pj[3] * vr_zoom * Y + pj[1] * Z));
        out[8 + j] = (float)Z;
    }
}
/* how far to the right the 2D goes for this eye, native pixels */
double vr_hud(int eye) {
    double ox, oy, h, w;
    gte_proj_params(&ox, &oy, &h, &w);
    return (eye ? -0.5 : 0.5) * vr_ipd * h * w * vr_zoom / vr_hud_z;
}
