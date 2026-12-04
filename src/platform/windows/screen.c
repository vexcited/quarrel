#include <initguid.h>
#include <windows.h>

#include <asyncinfo.h>
#include <audioclient.h>
#include <avrt.h>
#include <d3d11_4.h>
#include <dwmapi.h>
#include <mmdeviceapi.h>
#include <roapi.h>
#include <shobjidl.h>
#include <stdatomic.h>
#include <stdcountof.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include <windows.graphics.capture.h>
#include <windows.graphics.directx.direct3d11.interop.h>
#include <winstring.h>

#include <civue/window.h>

#include "voice/screen.h"
#include "win.h"

/* ========================================================================== */
/* a screen or a window through windows.graphics.capture: the system's own    */
/* picker says which, a pool of frames on the graphics card holds what it     */
/* shows, read back to memory on a thread of its own. what it plays comes     */
/* from wasapi's loopback of a tree of processes, on another thread:          */
/* everything but Quarrel's own, or only the tree of the window that was      */
/* picked when it is known for sure.                                          */
/* ========================================================================== */

typedef __x_ABI_CWindows_CGraphics_CCapture_CIGraphicsCaptureItem Item;
typedef __x_ABI_CWindows_CGraphics_CCapture_CIGraphicsCaptureSession Session;
typedef __x_ABI_CWindows_CGraphics_CCapture_CIGraphicsCaptureSession2 Session2;
typedef __x_ABI_CWindows_CGraphics_CCapture_CIGraphicsCaptureSession3 Session3;
typedef __x_ABI_CWindows_CGraphics_CCapture_CIGraphicsCaptureSessionStatics
  Sessions;
typedef __x_ABI_CWindows_CGraphics_CCapture_CIDirect3D11CaptureFramePool Pool;
typedef __x_ABI_CWindows_CGraphics_CCapture_CIDirect3D11CaptureFramePoolStatics2
  Pools;
typedef __x_ABI_CWindows_CGraphics_CCapture_CIDirect3D11CaptureFrame Frame;
typedef __x_ABI_CWindows_CGraphics_CDirectX_CDirect3D11_CIDirect3DDevice Device;
typedef __x_ABI_CWindows_CGraphics_CDirectX_CDirect3D11_CIDirect3DSurface
  Surface;
typedef __x_Windows_CGraphics_CDirectX_CDirect3D11_CIDirect3DDxgiInterfaceAccess
  Access;
typedef __x_ABI_CWindows_CFoundation_CIClosable Closable;
typedef __x_ABI_CWindows_CFoundation_CTimeSpan Span;
typedef __x_ABI_CWindows_CGraphics_CSizeInt32 Size;
typedef __FIAsyncOperation_1_Windows__CGraphics__CCapture__CGraphicsCaptureItem
  Picking;

#define IID_SESSION2 \
  IID___x_ABI_CWindows_CGraphics_CCapture_CIGraphicsCaptureSession2
#define IID_SESSION3 \
  IID___x_ABI_CWindows_CGraphics_CCapture_CIGraphicsCaptureSession3
#define IID_SESSIONS \
  IID___x_ABI_CWindows_CGraphics_CCapture_CIGraphicsCaptureSessionStatics
#define IID_POOLS \
  IID___x_ABI_CWindows_CGraphics_CCapture_CIDirect3D11CaptureFramePoolStatics2
#define IID_DEVICE \
  IID___x_ABI_CWindows_CGraphics_CDirectX_CDirect3D11_CIDirect3DDevice
#define IID_ACCESS \
  IID___x_Windows_CGraphics_CDirectX_CDirect3D11_CIDirect3DDxgiInterfaceAccess
#define IID_CLOSABLE IID___x_ABI_CWindows_CFoundation_CIClosable
#define IID_ON_PICKED \
  IID___FIAsyncOperationCompletedHandler_1_Windows__CGraphics__CCapture__CGraphicsCaptureItem
#define IID_ON_ARRIVED \
  IID___FITypedEventHandler_2_Windows__CGraphics__CCapture__CDirect3D11CaptureFramePool_IInspectable
#define IID_ON_CLOSED \
  IID___FITypedEventHandler_2_Windows__CGraphics__CCapture__CGraphicsCaptureItem_IInspectable

// the picker, and a session as windows 11's 24H2 knows it, which mingw's
// headers have not.
typedef struct Picker Picker;

typedef struct {
  HRESULT(STDMETHODCALLTYPE *QueryInterface)(Picker *, REFIID, void **);
  ULONG(STDMETHODCALLTYPE *AddRef)(Picker *);
  ULONG(STDMETHODCALLTYPE *Release)(Picker *);
  HRESULT(STDMETHODCALLTYPE *GetIids)(Picker *, ULONG *, IID **);
  HRESULT(STDMETHODCALLTYPE *GetRuntimeClassName)(Picker *, HSTRING *);
  HRESULT(STDMETHODCALLTYPE *GetTrustLevel)(Picker *, TrustLevel *);
  HRESULT(STDMETHODCALLTYPE *PickSingleItemAsync)(Picker *, Picking **);
} PickerVtbl;

struct Picker {
  const PickerVtbl *lpVtbl;
};

DEFINE_GUID(IID_Picker, 0x5a1711b3, 0xad79, 0x4b4a, 0x93, 0x36, 0x13, 0x18,
            0xfd, 0xde, 0x35, 0x39);

typedef struct Session5 Session5;

typedef struct {
  HRESULT(STDMETHODCALLTYPE *QueryInterface)(Session5 *, REFIID, void **);
  ULONG(STDMETHODCALLTYPE *AddRef)(Session5 *);
  ULONG(STDMETHODCALLTYPE *Release)(Session5 *);
  HRESULT(STDMETHODCALLTYPE *GetIids)(Session5 *, ULONG *, IID **);
  HRESULT(STDMETHODCALLTYPE *GetRuntimeClassName)(Session5 *, HSTRING *);
  HRESULT(STDMETHODCALLTYPE *GetTrustLevel)(Session5 *, TrustLevel *);
  HRESULT(STDMETHODCALLTYPE *get_MinUpdateInterval)(Session5 *, Span *);
  HRESULT(STDMETHODCALLTYPE *put_MinUpdateInterval)(Session5 *, Span);
} Session5Vtbl;

struct Session5 {
  const Session5Vtbl *lpVtbl;
};

DEFINE_GUID(IID_Session5, 0x67c0ea62, 0x1f85, 0x5061, 0x92, 0x5a, 0x23, 0x9b,
            0xe0, 0xac, 0x09, 0xcb);

// how wasapi is asked for what a tree of processes plays, or for all but
// it, which mingw's headers have not either.
typedef struct {
  uint32_t kind, process, mode;
} LoopbackOf;

enum : uint32_t {
  LOOPBACK_OF_PROCESSES = 1,
  LOOPBACK_OF_TREE = 0,
  LOOPBACK_BUT_TREE = 1,
};

HRESULT WINAPI
ActivateAudioInterfaceAsync(LPCWSTR path, REFIID iid, PROPVARIANT *how,
                            IActivateAudioInterfaceCompletionHandler *done,
                            IActivateAudioInterfaceAsyncOperation **operation);

// the first windows whose loopback tells processes apart: the 2004 of
// windows 10.
constexpr DWORD BUILD_OF_LOOPBACK = 19041;
// the most frames of sound a callback is handed at a time.
constexpr UINT32 FRAMES_MOST = 4096;
// what the loopback asks the engine for, in hundreds of nanoseconds.
constexpr REFERENCE_TIME BUFFER = 200'000;
// a picture is shown again when none came for this long, in microseconds:
// twice a second with room to spare.
constexpr uint64_t AGAIN = 400'000;

typedef struct {
  // the main thread's, each thread's, each handler's and each post on its
  // way.
  atomic_int refs;
  ScreenOptions o;
  ScreenEvents e;
  // the share is over, the threads leave: `leave` is set with it. `go` is
  // set once the main thread told the share started, no picture nor sound
  // is handed before. `arrived` is set at every picture the pool has, and
  // `activated` once the loopback may be opened.
  atomic_bool over;
  HANDLE leave, go, arrived, activated;
  // the main thread's from here on.
  HANDLE filming, listening;
  Picking *picking;
  Item *item;
  EventRegistrationToken closed;
  bool watched, told;
  char *name;
  // whose tree is heard, 0 for every one but Quarrel's.
  DWORD process;
} Share;

static Share *sharing;

static void release(Share *s) {
  if (atomic_fetch_sub(&s->refs, 1) != 1) {
    return;
  }

  HANDLE events[] = {s->leave, s->go, s->arrived, s->activated};

  for (size_t i = 0; i < countof(events); i++) {
    if (events[i] != nullptr) {
      CloseHandle(events[i]);
    }
  }

  free(s->name);
  free(s);
}

static void post(Share *s, void (*fn)(void *)) {
  atomic_fetch_add(&s->refs, 1);
  platform_post(fn, s);
}

static uint64_t now(void) {
  static LARGE_INTEGER frequency;
  LARGE_INTEGER ticks;

  if (frequency.QuadPart == 0) {
    QueryPerformanceFrequency(&frequency);
  }

  QueryPerformanceCounter(&ticks);
  return (uint64_t)((double)ticks.QuadPart * 1e6 / (double)frequency.QuadPart);
}

static DWORD build(void) {
  static DWORD known;
  RTL_OSVERSIONINFOW v = {.dwOSVersionInfoSize = sizeof v};
  LONG(WINAPI * version)(RTL_OSVERSIONINFOW *) =
    (void *)GetProcAddress(GetModuleHandleW(L"ntdll"), "RtlGetVersion");

  if (known == 0 && version != nullptr && version(&v) == 0) {
    known = v.dwBuildNumber;
  }

  return known;
}

static void *factory_of(const wchar_t *name, const IID *iid) {
  HSTRING class = nullptr;
  void *made = nullptr;

  if (FAILED(WindowsCreateString(name, (UINT32)wcslen(name), &class)) ||
      FAILED(RoGetActivationFactory(class, iid, &made))) {
    made = nullptr;
  }

  WindowsDeleteString(class);
  return made;
}

// what winrt wants closed rather than only let go of.
static void shut(void *object) {
  IUnknown *unknown = object;
  Closable *closable = nullptr;

  if (unknown == nullptr) {
    return;
  }

  if (SUCCEEDED(unknown->lpVtbl->QueryInterface(unknown, &IID_CLOSABLE,
                                                (void **)&closable))) {
    closable->lpVtbl->Close(closable);
    closable->lpVtbl->Release(closable);
  }

  unknown->lpVtbl->Release(unknown);
}

/* ========================================================================== */
/* what windows calls back, on threads of its own: a handler is of one of the */
/* interfaces below, taken from any thread, and holds the share it tells.     */
/* ========================================================================== */

typedef struct {
  const void *lpVtbl;
  atomic_int refs;
  const IID *iid;
  Share *share;
} Handler;

static HRESULT STDMETHODCALLTYPE handler_query(Handler *h, REFIID iid,
                                               void **out) {
  if (IsEqualIID(iid, &IID_IUnknown) || IsEqualIID(iid, &IID_IAgileObject) ||
      IsEqualIID(iid, h->iid)) {
    atomic_fetch_add(&h->refs, 1);
    *out = h;
    return S_OK;
  }

  *out = nullptr;
  return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE handler_retain(Handler *h) {
  return (ULONG)atomic_fetch_add(&h->refs, 1) + 1;
}

static ULONG STDMETHODCALLTYPE handler_release(Handler *h) {
  int left = atomic_fetch_sub(&h->refs, 1) - 1;

  if (left == 0) {
    release(h->share);
    free(h);
  }

  return (ULONG)left;
}

static Handler *handler_new(const void *vtbl, const IID *iid, Share *s) {
  Handler *h = malloc(sizeof *h);

  if (h == nullptr) {
    return nullptr;
  }

  *h = (Handler){.lpVtbl = vtbl, .iid = iid, .share = s};
  atomic_init(&h->refs, 1);
  atomic_fetch_add(&s->refs, 1);
  return h;
}

static void on_picked(void *ctx);
static void on_ended(void *ctx);

static HRESULT STDMETHODCALLTYPE picked(Handler *h, Picking *, AsyncStatus) {
  post(h->share, on_picked);
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE arrived(Handler *h, IInspectable *,
                                         IInspectable *) {
  SetEvent(h->share->arrived);
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE closed(Handler *h, IInspectable *,
                                        IInspectable *) {
  post(h->share, on_ended);
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE
activated(Handler *h, IActivateAudioInterfaceAsyncOperation *) {
  SetEvent(h->share->activated);
  return S_OK;
}

static const struct {
  HRESULT(STDMETHODCALLTYPE *QueryInterface)(Handler *, REFIID, void **);
  ULONG(STDMETHODCALLTYPE *AddRef)(Handler *);
  ULONG(STDMETHODCALLTYPE *Release)(Handler *);
  HRESULT(STDMETHODCALLTYPE *Invoke)(Handler *, Picking *, AsyncStatus);
} PICKED = {handler_query, handler_retain, handler_release, picked};

static const struct {
  HRESULT(STDMETHODCALLTYPE *QueryInterface)(Handler *, REFIID, void **);
  ULONG(STDMETHODCALLTYPE *AddRef)(Handler *);
  ULONG(STDMETHODCALLTYPE *Release)(Handler *);
  HRESULT(STDMETHODCALLTYPE *Invoke)(Handler *, IInspectable *, IInspectable *);
} ARRIVED = {handler_query, handler_retain, handler_release, arrived},
  CLOSED = {handler_query, handler_retain, handler_release, closed};

static const struct {
  HRESULT(STDMETHODCALLTYPE *QueryInterface)(Handler *, REFIID, void **);
  ULONG(STDMETHODCALLTYPE *AddRef)(Handler *);
  ULONG(STDMETHODCALLTYPE *Release)(Handler *);
  HRESULT(STDMETHODCALLTYPE *ActivateCompleted)(
    Handler *, IActivateAudioInterfaceAsyncOperation *);
} ACTIVATED = {handler_query, handler_retain, handler_release, activated};

/* ========================================================================== */
/* the pictures, on a thread of their own.                                    */
/* ========================================================================== */

typedef struct {
  ID3D11Device *device;
  ID3D11DeviceContext *context;
  // the same device as winrt knows it.
  Device *shared;
  Pool *pool;
  Session *session;
  Handler *on_arrived;
  EventRegistrationToken arrived;
  bool watched;
  // the size the pool was made for, which follows what is shared.
  Size sized;
  // the last frame the pool had, not read yet.
  Frame *held;
  // the last one read, in memory the cpu may map: `wide` by `tall`, of
  // which the picture is `width` by `height`.
  ID3D11Texture2D *copy;
  uint32_t wide, tall, width, height;
} Capture;

static HRESULT device_open(Capture *c) {
  static const D3D_DRIVER_TYPE KINDS[] = {D3D_DRIVER_TYPE_HARDWARE,
                                          D3D_DRIVER_TYPE_WARP};
  ID3D11Multithread *guarded = nullptr;
  IDXGIDevice *dxgi = nullptr;
  IInspectable *made = nullptr;
  HRESULT hr = E_FAIL;

  // the graphics card, or windows' own drawing on the cpu where there is
  // none.
  for (size_t i = 0; FAILED(hr) && i < countof(KINDS); i++) {
    hr = D3D11CreateDevice(nullptr, KINDS[i], nullptr,
                           D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0,
                           D3D11_SDK_VERSION, &c->device, nullptr, &c->context);
  }

  if (FAILED(hr)) {
    return hr;
  }

  // the pool draws with the device from threads of its own.
  if (SUCCEEDED(c->context->lpVtbl->QueryInterface(
        c->context, &IID_ID3D11Multithread, (void **)&guarded))) {
    guarded->lpVtbl->SetMultithreadProtected(guarded, true);
    guarded->lpVtbl->Release(guarded);
  }

  hr = c->device->lpVtbl->QueryInterface(c->device, &IID_IDXGIDevice,
                                         (void **)&dxgi);

  if (SUCCEEDED(hr)) {
    hr = CreateDirect3D11DeviceFromDXGIDevice(dxgi, &made);
    dxgi->lpVtbl->Release(dxgi);
  }

  if (SUCCEEDED(hr)) {
    hr = made->lpVtbl->QueryInterface(made, &IID_DEVICE, (void **)&c->shared);
    made->lpVtbl->Release(made);
  }

  return hr;
}

// the cursor is in the pictures, the yellow border windows draws around
// what is captured is not where it lets an app say so, and no more
// pictures are made than are sent where it can be told.
static void session_tune(Session *session, uint32_t fps) {
  Session2 *second = nullptr;
  Session3 *third = nullptr;
  Session5 *fifth = nullptr;

  if (SUCCEEDED(session->lpVtbl->QueryInterface(session, &IID_SESSION2,
                                                (void **)&second))) {
    second->lpVtbl->put_IsCursorCaptureEnabled(second, true);
    second->lpVtbl->Release(second);
  }

  if (SUCCEEDED(session->lpVtbl->QueryInterface(session, &IID_SESSION3,
                                                (void **)&third))) {
    third->lpVtbl->put_IsBorderRequired(third, false);
    third->lpVtbl->Release(third);
  }

  if (SUCCEEDED(session->lpVtbl->QueryInterface(session, &IID_Session5,
                                                (void **)&fifth))) {
    // a little under the gap between two frames, or one in two that comes
    // a moment early is held back for the next.
    fifth->lpVtbl->put_MinUpdateInterval(fifth,
                                         (Span){10'000'000 / fps * 7 / 8});
    fifth->lpVtbl->Release(fifth);
  }
}

static HRESULT capture_open(Share *s, Capture *c) {
  Pools *pools = nullptr;
  HRESULT hr = device_open(c);

  if (SUCCEEDED(hr)) {
    pools = factory_of(L"Windows.Graphics.Capture.Direct3D11CaptureFramePool",
                       &IID_POOLS);
    hr = pools != nullptr ? s->item->lpVtbl->get_Size(s->item, &c->sized)
                          : E_NOINTERFACE;
  }

  // a window that is minimized has no size.
  c->sized.Width = c->sized.Width > 0 ? c->sized.Width : 1;
  c->sized.Height = c->sized.Height > 0 ? c->sized.Height : 1;

  if (SUCCEEDED(hr)) {
    hr = pools->lpVtbl->CreateFreeThreaded(
      pools, c->shared, DirectXPixelFormat_B8G8R8A8UIntNormalized, 2, c->sized,
      &c->pool);
  }

  if (SUCCEEDED(hr)) {
    c->on_arrived = handler_new(&ARRIVED, &IID_ON_ARRIVED, s);
    hr = c->on_arrived != nullptr
           ? c->pool->lpVtbl->add_FrameArrived(c->pool, (void *)c->on_arrived,
                                               &c->arrived)
           : E_OUTOFMEMORY;
    c->watched = SUCCEEDED(hr);
  }

  if (SUCCEEDED(hr)) {
    hr = c->pool->lpVtbl->CreateCaptureSession(c->pool, s->item, &c->session);
  }

  if (SUCCEEDED(hr)) {
    session_tune(c->session, s->o.fps);
    hr = c->session->lpVtbl->StartCapture(c->session);
  }

  if (pools != nullptr) {
    pools->lpVtbl->Release(pools);
  }

  return hr;
}

static void drop_held(Capture *c) {
  shut(c->held);
  c->held = nullptr;
}

static void capture_close(Capture *c) {
  drop_held(c);
  shut(c->session);

  if (c->watched) {
    c->pool->lpVtbl->remove_FrameArrived(c->pool, c->arrived);
  }

  shut(c->pool);

  if (c->on_arrived != nullptr) {
    handler_release(c->on_arrived);
  }

  if (c->copy != nullptr) {
    c->copy->lpVtbl->Release(c->copy);
  }

  if (c->shared != nullptr) {
    c->shared->lpVtbl->Release(c->shared);
  }

  if (c->context != nullptr) {
    c->context->lpVtbl->Release(c->context);
  }

  if (c->device != nullptr) {
    c->device->lpVtbl->Release(c->device);
  }
}

// keeps the last frame the pool has, which has room for the next once it
// is taken.
static void hold(Capture *c) {
  Frame *frame = nullptr;

  while (SUCCEEDED(c->pool->lpVtbl->TryGetNextFrame(c->pool, &frame)) &&
         frame != nullptr) {
    drop_held(c);
    c->held = frame;
    frame = nullptr;
  }
}

// reads the frame held back from the graphics card. false when the card
// would not.
static bool copy(Capture *c) {
  Surface *surface = nullptr;
  Access *access = nullptr;
  ID3D11Texture2D *texture = nullptr;
  D3D11_TEXTURE2D_DESC desc = {};
  Size content = {};
  bool copied = false;

  c->held->lpVtbl->get_ContentSize(c->held, &content);

  if (SUCCEEDED(c->held->lpVtbl->get_Surface(c->held, &surface)) &&
      SUCCEEDED(surface->lpVtbl->QueryInterface(surface, &IID_ACCESS,
                                                (void **)&access)) &&
      SUCCEEDED(access->lpVtbl->GetInterface(access, &IID_ID3D11Texture2D,
                                             (void **)&texture))) {
    texture->lpVtbl->GetDesc(texture, &desc);

    if (c->copy != nullptr &&
        (c->wide != desc.Width || c->tall != desc.Height)) {
      c->copy->lpVtbl->Release(c->copy);
      c->copy = nullptr;
    }

    if (c->copy == nullptr) {
      D3D11_TEXTURE2D_DESC readable = {
        .Width = desc.Width,
        .Height = desc.Height,
        .MipLevels = 1,
        .ArraySize = 1,
        .Format = desc.Format,
        .SampleDesc.Count = 1,
        .Usage = D3D11_USAGE_STAGING,
        .CPUAccessFlags = D3D11_CPU_ACCESS_READ,
      };

      if (FAILED(c->device->lpVtbl->CreateTexture2D(c->device, &readable,
                                                    nullptr, &c->copy))) {
        c->copy = nullptr;
      }
    }

    if (c->copy != nullptr) {
      c->context->lpVtbl->CopyResource(c->context, (ID3D11Resource *)c->copy,
                                       (ID3D11Resource *)texture);
      c->wide = desc.Width;
      c->tall = desc.Height;
      // a window that grew shows whole from the next frame on.
      c->width = (uint32_t)content.Width < desc.Width ? (uint32_t)content.Width
                                                      : desc.Width;
      c->height = (uint32_t)content.Height < desc.Height
                    ? (uint32_t)content.Height
                    : desc.Height;
      copied = c->width > 0 && c->height > 0;
    }
  }

  if (texture != nullptr) {
    texture->lpVtbl->Release(texture);
  }

  if (access != nullptr) {
    access->lpVtbl->Release(access);
  }

  if (surface != nullptr) {
    surface->lpVtbl->Release(surface);
  }

  drop_held(c);

  // the pool makes its frames at the size the window has now.
  if (content.Width > 0 && content.Height > 0 &&
      (content.Width != c->sized.Width || content.Height != c->sized.Height) &&
      SUCCEEDED(c->pool->lpVtbl->Recreate(
        c->pool, c->shared, DirectXPixelFormat_B8G8R8A8UIntNormalized, 2,
        content))) {
    c->sized = content;
  }

  return copied;
}

// hands the last frame read over. false when the card would not.
static bool show(Share *s, Capture *c, uint64_t time) {
  D3D11_MAPPED_SUBRESOURCE mapped = {};
  ID3D11Resource *resource = (ID3D11Resource *)c->copy;

  if (FAILED(c->context->lpVtbl->Map(c->context, resource, 0, D3D11_MAP_READ, 0,
                                     &mapped))) {
    return false;
  }

  VideoFrame f = {
    .format = FRAME_BGRA,
    .width = c->width,
    .height = c->height,
    .planes = {mapped.pData},
    .strides = {mapped.RowPitch},
    .time = time,
  };

  s->e.frame(s->e.ctx, &f);
  c->context->lpVtbl->Unmap(c->context, resource, 0);
  return true;
}

// until the share is over. false when the graphics card was lost.
static bool capture_run(Share *s, Capture *c) {
  HANDLE waits[] = {s->leave, s->arrived};
  // a frame that comes a little early is not held for the next one.
  uint64_t apart = 1'000'000 / s->o.fps * 7 / 8, sent = 0;

  for (;;) {
    uint64_t at = now(), since = at - sent;
    DWORD wait = INFINITE;

    if (c->held != nullptr) {
      wait = since < apart ? (DWORD)((apart - since + 999) / 1000) : 0;
    }
    else if (c->copy != nullptr) {
      wait = since < AGAIN ? (DWORD)((AGAIN - since + 999) / 1000) : 0;
    }

    switch (WaitForMultipleObjects(2, waits, false, wait)) {
      case WAIT_OBJECT_0:
        return true;
      case WAIT_OBJECT_0 + 1:
        hold(c);
        break;
      case WAIT_TIMEOUT:
        break;
      default:
        return false;
    }

    at = now();
    since = at - sent;

    // the newest frame once it is time for one, the last again while
    // nothing moves.
    if (c->held != nullptr && since >= apart) {
      if (!copy(c)) {
        continue;
      }
    }
    else if (c->held != nullptr || c->copy == nullptr || since < AGAIN) {
      continue;
    }

    if (!show(s, c, at)) {
      return false;
    }

    sent = at;
  }
}

static void on_started(void *ctx);
static void on_refused(void *ctx);

static DWORD WINAPI film(void *arg) {
  Share *s = arg;
  Capture c = {};
  HANDLE waits[] = {s->leave, s->go};
  HRESULT winrt = RoInitialize(RO_INIT_MULTITHREADED);
  HRESULT hr = capture_open(s, &c);

  if (FAILED(hr)) {
    fprintf(stderr, "quarrel: the screen capture failed: 0x%08lx\n",
            (unsigned long)hr);
    post(s, on_refused);
  }
  else {
    post(s, on_started);

    if (WaitForMultipleObjects(2, waits, false, INFINITE) ==
          WAIT_OBJECT_0 + 1 &&
        !capture_run(s, &c)) {
      fprintf(stderr, "quarrel: the screen capture was lost\n");
      post(s, on_ended);
    }
  }

  capture_close(&c);

  if (SUCCEEDED(winrt)) {
    RoUninitialize();
  }

  release(s);
  return 0;
}

/* ========================================================================== */
/* what is played, on a thread of its own at the priority of mmcss.           */
/* ========================================================================== */

typedef struct {
  IAudioClient *client;
  IAudioCaptureClient *capture;
  HANDLE ready;
} Loopback;

static HRESULT loopback_open(Share *s, Loopback *l) {
  LoopbackOf of = {
    .kind = LOOPBACK_OF_PROCESSES,
    .process = s->process != 0 ? s->process : GetCurrentProcessId(),
    .mode = s->process != 0 ? LOOPBACK_OF_TREE : LOOPBACK_BUT_TREE,
  };
  PROPVARIANT how = {.vt = VT_BLOB,
                     .blob = {.cbSize = sizeof of, .pBlobData = (BYTE *)&of}};
  Handler *done =
    handler_new(&ACTIVATED, &IID_IActivateAudioInterfaceCompletionHandler, s);
  IActivateAudioInterfaceAsyncOperation *operation = nullptr;
  IUnknown *made = nullptr;
  HANDLE waits[] = {s->leave, s->activated};
  HRESULT hr =
    done != nullptr
      ? ActivateAudioInterfaceAsync(L"VAD\\Process_Loopback", &IID_IAudioClient,
                                    &how, (void *)done, &operation)
      : E_OUTOFMEMORY;

  if (SUCCEEDED(hr) &&
      WaitForMultipleObjects(2, waits, false, INFINITE) != WAIT_OBJECT_0 + 1) {
    hr = E_ABORT;
  }

  if (SUCCEEDED(hr)) {
    HRESULT how_it_went = E_FAIL;

    hr = operation->lpVtbl->GetActivateResult(operation, &how_it_went, &made);
    hr = SUCCEEDED(hr) ? how_it_went : hr;
  }

  if (SUCCEEDED(hr)) {
    hr = made->lpVtbl->QueryInterface(made, &IID_IAudioClient,
                                      (void **)&l->client);
  }

  if (made != nullptr) {
    made->lpVtbl->Release(made);
  }

  if (operation != nullptr) {
    operation->lpVtbl->Release(operation);
  }

  if (done != nullptr) {
    handler_release(done);
  }

  if (FAILED(hr)) {
    return hr;
  }

  // a loopback of processes has no format of its own, it gives the one it
  // is asked for.
  WAVEFORMATEX format = {
    .wFormatTag = WAVE_FORMAT_IEEE_FLOAT,
    .nChannels = 2,
    .nSamplesPerSec = 48000,
    .nAvgBytesPerSec = 48000 * 2 * sizeof(float),
    .nBlockAlign = 2 * sizeof(float),
    .wBitsPerSample = 32,
  };
  IAudioClient *c = l->client;

  hr = c->lpVtbl->Initialize(c, AUDCLNT_SHAREMODE_SHARED,
                             AUDCLNT_STREAMFLAGS_LOOPBACK |
                               AUDCLNT_STREAMFLAGS_EVENTCALLBACK |
                               AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM |
                               AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY,
                             BUFFER, 0, &format, nullptr);

  if (SUCCEEDED(hr)) {
    hr = c->lpVtbl->SetEventHandle(c, l->ready);
  }

  if (SUCCEEDED(hr)) {
    hr =
      c->lpVtbl->GetService(c, &IID_IAudioCaptureClient, (void **)&l->capture);
  }

  return SUCCEEDED(hr) ? c->lpVtbl->Start(c) : hr;
}

static void loopback_close(Loopback *l) {
  if (l->client != nullptr) {
    l->client->lpVtbl->Stop(l->client);
  }

  if (l->capture != nullptr) {
    l->capture->lpVtbl->Release(l->capture);
  }

  if (l->client != nullptr) {
    l->client->lpVtbl->Release(l->client);
  }

  if (l->ready != nullptr) {
    CloseHandle(l->ready);
  }
}

static HRESULT heard(Share *s, Loopback *l) {
  static const float quiet[FRAMES_MOST * 2];
  UINT32 next = 0;
  HRESULT hr;

  while (
    SUCCEEDED(hr = l->capture->lpVtbl->GetNextPacketSize(l->capture, &next)) &&
    next > 0) {
    BYTE *data = nullptr;
    UINT32 frames = 0;
    DWORD flags = 0;

    hr = l->capture->lpVtbl->GetBuffer(l->capture, &data, &frames, &flags,
                                       nullptr, nullptr);

    if (FAILED(hr)) {
      return hr;
    }

    const float *played =
      flags & AUDCLNT_BUFFERFLAGS_SILENT ? nullptr : (const float *)data;

    for (UINT32 at = 0; at < frames; at += FRAMES_MOST) {
      UINT32 n = frames - at < FRAMES_MOST ? frames - at : FRAMES_MOST;

      s->e.sound(s->e.ctx, played != nullptr ? played + (size_t)at * 2 : quiet,
                 n);
    }

    l->capture->lpVtbl->ReleaseBuffer(l->capture, frames);
  }

  return hr;
}

static DWORD WINAPI listen(void *arg) {
  Share *s = arg;
  DWORD task_index = 0;
  HANDLE task = AvSetMmThreadCharacteristicsW(L"Pro Audio", &task_index);
  HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
  Loopback l = {.ready = CreateEventW(nullptr, false, false, nullptr)};
  HANDLE first[] = {s->leave, s->go}, waits[] = {s->leave, l.ready};

  if (WaitForMultipleObjects(2, first, false, INFINITE) == WAIT_OBJECT_0 + 1) {
    HRESULT hr = l.ready != nullptr ? loopback_open(s, &l) : E_OUTOFMEMORY;

    while (SUCCEEDED(hr) && WaitForMultipleObjects(2, waits, false, INFINITE) ==
                              WAIT_OBJECT_0 + 1) {
      hr = heard(s, &l);
    }

    // the share goes on without its sound.
    if (FAILED(hr) && !atomic_load(&s->over)) {
      fprintf(stderr, "quarrel: the sound of the screen failed: 0x%08lx\n",
              (unsigned long)hr);
    }
  }

  loopback_close(&l);

  if (task != nullptr) {
    AvRevertMmThreadCharacteristics(task);
  }

  if (SUCCEEDED(com)) {
    CoUninitialize();
  }

  release(s);
  return 0;
}

/* ========================================================================== */
/* whose sound a window's is. the picker says what was picked by its name    */
/* and its size alone: the window is the one on screen that has both, when   */
/* there is one and only one.                                                */
/* ========================================================================== */

typedef struct {
  const wchar_t *title;
  Size size;
  HWND found;
  unsigned count;
} Search;

static bool sized(HWND window, Size size) {
  RECT frame = {}, whole = {}, inside = {};

  DwmGetWindowAttribute(window, DWMWA_EXTENDED_FRAME_BOUNDS, &frame,
                        sizeof frame);
  GetWindowRect(window, &whole);
  GetClientRect(window, &inside);

  const RECT *all[] = {&frame, &whole, &inside};

  for (size_t i = 0; i < countof(all); i++) {
    if (all[i]->right - all[i]->left == size.Width &&
        all[i]->bottom - all[i]->top == size.Height) {
      return true;
    }
  }

  return false;
}

static BOOL CALLBACK on_window(HWND window, LPARAM arg) {
  Search *s = (Search *)arg;
  wchar_t title[512];
  DWORD cloaked = 0;

  DwmGetWindowAttribute(window, DWMWA_CLOAKED, &cloaked, sizeof cloaked);

  if (IsWindowVisible(window) && cloaked == 0 &&
      GetWindowTextW(window, title, countof(title)) > 0 &&
      wcscmp(title, s->title) == 0) {
    s->count++;

    if (sized(window, s->size)) {
      s->found = window;
    }
  }

  return true;
}

// the process of the window that was picked, 0 for a screen or when it
// cannot be told for sure.
static DWORD process_of(const wchar_t *title, Size size) {
  Search s = {.title = title, .size = size};
  wchar_t kind[64] = L"";
  DWORD process = 0;

  EnumWindows(on_window, (LPARAM)&s);

  if (s.count != 1 || s.found == nullptr) {
    return 0;
  }

  // an app of the store is drawn in a window of a host that plays nothing,
  // its own is the one inside.
  GetClassNameW(s.found, kind, countof(kind));

  if (wcscmp(kind, L"ApplicationFrameWindow") == 0) {
    s.found =
      FindWindowExW(s.found, nullptr, L"Windows.UI.Core.CoreWindow", nullptr);
  }

  if (s.found != nullptr) {
    GetWindowThreadProcessId(s.found, &process);
  }

  return process;
}

/* ========================================================================== */
/* the main thread's side.                                                    */
/* ========================================================================== */

// the picker is a window of a program of the system's, inside a frame the
// shell draws.
static BOOL CALLBACK on_picker_part(HWND window, LPARAM arg) {
  wchar_t kind[64] = L"", path[MAX_PATH] = L"";
  DWORD process = 0, len = countof(path);

  GetClassNameW(window, kind, countof(kind));
  GetWindowThreadProcessId(window, &process);

  if (wcscmp(kind, L"Windows.UI.Core.CoreWindow") != 0) {
    return true;
  }

  HANDLE handle =
    OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, false, process);

  if (handle != nullptr) {
    const wchar_t *name = nullptr;

    if (QueryFullProcessImageNameW(handle, 0, path, &len) &&
        (name = wcsrchr(path, L'\\')) != nullptr &&
        _wcsicmp(name + 1, L"CapturePicker.exe") == 0) {
      *(bool *)arg = true;
    }

    CloseHandle(handle);
  }

  return true;
}

static BOOL CALLBACK on_frame(HWND window, LPARAM arg) {
  Search *s = (Search *)arg;
  wchar_t kind[64] = L"";
  bool picker = false;

  GetClassNameW(window, kind, countof(kind));

  if (IsWindowVisible(window) && wcscmp(kind, L"ApplicationFrameWindow") == 0) {
    EnumChildWindows(window, on_picker_part, (LPARAM)&picker);
  }

  if (picker) {
    s->found = window;
    s->count++;
  }

  return true;
}

// a pick that is cancelled leaves its picker open, over a window of
// Quarrel's that stays out of reach for as long: it is closed as its own
// button closes it. of several, which one is Quarrel's cannot be told, and
// they are left to the user.
static void picker_close(void) {
  Search s = {};

  EnumWindows(on_frame, (LPARAM)&s);

  if (s.count == 1) {
    PostMessageW(s.found, WM_CLOSE, 0, 0);
  }
}

// ends the share: once it returned nothing of it runs on a thread anymore.
static void end(Share *s) {
  HANDLE *threads[] = {&s->filming, &s->listening};

  sharing = nullptr;
  atomic_store(&s->over, true);
  SetEvent(s->leave);

  if (s->picking != nullptr) {
    IAsyncInfo *info = nullptr;

    if (SUCCEEDED(s->picking->lpVtbl->QueryInterface(
          s->picking, &IID_IAsyncInfo, (void **)&info))) {
      info->lpVtbl->Cancel(info);
      info->lpVtbl->Release(info);
    }

    s->picking->lpVtbl->Release(s->picking);
    s->picking = nullptr;
    picker_close();
  }

  for (size_t i = 0; i < countof(threads); i++) {
    if (*threads[i] != nullptr) {
      WaitForSingleObject(*threads[i], INFINITE);
      CloseHandle(*threads[i]);
      *threads[i] = nullptr;
    }
  }

  if (s->item != nullptr) {
    if (s->watched) {
      s->item->lpVtbl->remove_Closed(s->item, s->closed);
    }

    s->item->lpVtbl->Release(s->item);
    s->item = nullptr;
  }

  release(s);
}

static void refuse(Share *s) {
  ScreenEvents e = s->e;

  end(s);
  e.picked(e.ctx, false);
}

static void on_started(void *ctx) {
  Share *s = ctx;

  if (s == sharing) {
    s->told = true;
    s->e.picked(s->e.ctx, true);
    SetEvent(s->go);
  }

  release(s);
}

static void on_refused(void *ctx) {
  Share *s = ctx;

  if (s == sharing) {
    refuse(s);
  }

  release(s);
}

// the window closed, or the capture was lost: before the share was told to
// have started, it never did.
static void on_ended(void *ctx) {
  Share *s = ctx;

  if (s == sharing && !s->told) {
    refuse(s);
  }
  else if (s == sharing) {
    ScreenEvents e = s->e;

    end(s);

    if (e.ended != nullptr) {
      e.ended(e.ctx);
    }
  }

  release(s);
}

static HANDLE thread_of(Share *s, DWORD(WINAPI *run)(void *)) {
  atomic_fetch_add(&s->refs, 1);

  HANDLE thread = CreateThread(nullptr, 0, run, s, 0, nullptr);

  if (thread == nullptr) {
    atomic_fetch_sub(&s->refs, 1);
  }

  return thread;
}

// starts on what the user picked. false when it could not.
static bool start(Share *s, Item *item) {
  HSTRING name = nullptr;
  Size size = {};
  Handler *on_closed = handler_new(&CLOSED, &IID_ON_CLOSED, s);

  s->item = item;
  item->lpVtbl->get_Size(item, &size);

  if (SUCCEEDED(item->lpVtbl->get_DisplayName(item, &name))) {
    const wchar_t *title = WindowsGetStringRawBuffer(name, nullptr);

    s->name = win_utf8(title);
    s->process = process_of(title, size);
    WindowsDeleteString(name);
  }

  if (on_closed != nullptr) {
    s->watched =
      SUCCEEDED(item->lpVtbl->add_Closed(item, (void *)on_closed, &s->closed));
    handler_release(on_closed);
  }

  s->filming = thread_of(s, film);

  // what Quarrel plays is never shared, its own window is shared without.
  if (s->filming != nullptr && s->o.sound && s->e.sound != nullptr &&
      screen_has_sound() && s->process != GetCurrentProcessId()) {
    s->listening = thread_of(s, listen);
  }

  return s->filming != nullptr;
}

// the picker closed: on a window or a screen, or on nothing.
static void on_picked(void *ctx) {
  Share *s = ctx;

  if (s == sharing && s->picking != nullptr) {
    Item *item = nullptr;

    s->picking->lpVtbl->GetResults(s->picking, &item);
    s->picking->lpVtbl->Release(s->picking);
    s->picking = nullptr;

    if (item == nullptr || !start(s, item)) {
      refuse(s);
    }
  }

  release(s);
}

static BOOL CALLBACK on_own_window(HWND window, LPARAM out) {
  if (IsWindowVisible(window)) {
    *(HWND *)out = window;
    return false;
  }

  return true;
}

// the window the picker opens over: Quarrel's, or the first one the thread
// shows when a tool has no window of civue's.
static HWND owner(void) {
  HWND window = civue_window_hwnd();

  if (window == nullptr) {
    EnumThreadWindows(GetCurrentThreadId(), on_own_window, (LPARAM)&window);
  }

  return window;
}

// opens the picker, which a program that is not packaged has to give its
// window to.
static HRESULT pick(Share *s) {
  static const wchar_t NAME[] =
    L"Windows.Graphics.Capture.GraphicsCapturePicker";
  HSTRING class = nullptr;
  IInspectable *made = nullptr;
  IInitializeWithWindow *windowed = nullptr;
  Picker *picker = nullptr;
  Handler *done = handler_new(&PICKED, &IID_ON_PICKED, s);
  HWND window = owner();
  HRESULT hr = done != nullptr && window != nullptr ? S_OK : E_FAIL;

  if (SUCCEEDED(hr)) {
    hr = WindowsCreateString(NAME, countof(NAME) - 1, &class);
  }

  if (SUCCEEDED(hr)) {
    hr = RoActivateInstance(class, &made);
  }

  if (SUCCEEDED(hr)) {
    hr = made->lpVtbl->QueryInterface(made, &IID_IInitializeWithWindow,
                                      (void **)&windowed);
  }

  if (SUCCEEDED(hr)) {
    hr = windowed->lpVtbl->Initialize(windowed, window);
  }

  if (SUCCEEDED(hr)) {
    hr = made->lpVtbl->QueryInterface(made, &IID_Picker, (void **)&picker);
  }

  if (SUCCEEDED(hr)) {
    hr = picker->lpVtbl->PickSingleItemAsync(picker, &s->picking);
  }

  if (SUCCEEDED(hr)) {
    hr = s->picking->lpVtbl->put_Completed(s->picking, (void *)done);
  }

  if (picker != nullptr) {
    picker->lpVtbl->Release(picker);
  }

  if (windowed != nullptr) {
    windowed->lpVtbl->Release(windowed);
  }

  if (made != nullptr) {
    made->lpVtbl->Release(made);
  }

  if (done != nullptr) {
    handler_release(done);
  }

  WindowsDeleteString(class);
  return hr;
}

// whether this windows captures at all: from the 1903 of windows 10 on.
static bool supported(void) {
  static int state;

  if (state == 0) {
    HRESULT winrt = RoInitialize(RO_INIT_SINGLETHREADED);
    Sessions *sessions =
      SUCCEEDED(winrt) || winrt == RPC_E_CHANGED_MODE
        ? factory_of(L"Windows.Graphics.Capture.GraphicsCaptureSession",
                     &IID_SESSIONS)
        : nullptr;
    boolean can = false;

    if (sessions != nullptr) {
      sessions->lpVtbl->IsSupported(sessions, &can);
      sessions->lpVtbl->Release(sessions);
    }

    state = can ? 1 : -1;
  }

  return state > 0;
}

bool screen_share(const ScreenOptions *o, const ScreenEvents *e) {
  Share *s = nullptr;

  if (sharing != nullptr || !win_com() || !supported() ||
      (s = calloc(1, sizeof *s)) == nullptr) {
    return false;
  }

  s->o = *o;
  s->o.fps = o->fps > 0 && o->fps <= 240 ? o->fps : 30;
  s->e = *e;
  atomic_init(&s->refs, 1);
  s->leave = CreateEventW(nullptr, true, false, nullptr);
  s->go = CreateEventW(nullptr, true, false, nullptr);
  s->arrived = CreateEventW(nullptr, false, false, nullptr);
  s->activated = CreateEventW(nullptr, false, false, nullptr);
  sharing = s;

  HRESULT hr = s->leave != nullptr && s->go != nullptr &&
                   s->arrived != nullptr && s->activated != nullptr
                 ? pick(s)
                 : E_OUTOFMEMORY;

  if (FAILED(hr)) {
    fprintf(stderr, "quarrel: the screen picker failed: 0x%08lx\n",
            (unsigned long)hr);
    end(s);
    return false;
  }

  return true;
}

void screen_stop(void) {
  if (sharing != nullptr) {
    end(sharing);
  }
}

bool screen_sharing(void) {
  return sharing != nullptr;
}

const char *screen_name(void) {
  return sharing != nullptr && sharing->name != nullptr ? sharing->name : "";
}

bool screen_has_sound(void) {
  return build() >= BUILD_OF_LOOPBACK;
}

// what there is to share is only shown by the system's picker, and a share
// keeps how it started.
bool screen_lists(void) {
  return false;
}

void screen_look(const ScreenLooks *) {
}

void screen_unlook(void) {
}

void screen_allow(void) {
}

bool screen_adjusts(void) {
  return false;
}

void screen_adjust(const ScreenOptions *) {
}
