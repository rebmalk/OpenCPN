/**************************************************************************
 *   Copyright (C) 2013 by David S. Register                               *
 *                                                                         *
 *   This program is free software; you can redistribute it and/or modify  *
 *   it under the terms of the GNU General Public License as published by  *
 *   the Free Software Foundation; either version 2 of the License, or     *
 *   (at your option) any later version.                                   *
 *                                                                         *
 *   This program is distributed in the hope that it will be useful,       *
 *   but WITHOUT ANY WARRANTY; without even the implied warranty of        *
 *   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the         *
 *   GNU General Public License for more details.                          *
 *                                                                         *
 *   You should have received a copy of the GNU General Public License     *
 *   along with this program; if not, see <https://www.gnu.org/licenses/>. *
 **************************************************************************/

/**
 * \file
 *
 * Implement rollover_win.h -- TBD
 */

#include "gl_headers.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>

#include <wx/wxprec.h>

#include <wx/bitmap.h>
#include <wx/dcmemory.h>
#include <wx/dcscreen.h>

#include "model/base_platform.h"
#include "model/config_vars.h"
#include "model/gui_vars.h"

#include "ocpndc.h"
#include "rollover_win.h"
#include "timers.h"
#include "navutil.h"
#include "font_mgr.h"
#include "ocpn_plugin.h"
#include "color_handler.h"
#include "ocpn_platform.h"
#include "user_colors.h"

#ifdef ocpnUSE_GL
#include "gl_chart_canvas.h"
#include "chcanv.h"
#endif

#ifdef ocpnUSE_GL
extern GLenum g_texture_rectangle_format;
#endif

namespace {

/**
 * Look of the AIS target rollover: a translucent light gray box with rounded
 * corners and a dark gray border. Change the values here to restyle it.
 */
struct AisBoxStyle {
  wxColour fill;
  wxColour border;
  double radius;        // Corner radius, pixels
  double border_width;  // pixels

  AisBoxStyle() {
    switch (user_colors::GetColorScheme()) {
      case GLOBAL_COLOR_SCHEME_DUSK:
        fill = wxColour(110, 110, 110);
        break;
      case GLOBAL_COLOR_SCHEME_NIGHT:
        fill = wxColour(72, 72, 72);
        break;
      default:
        fill = wxColour(211, 211, 211);
        break;
    }
    border =
        wxColour(fill.Red() * 2 / 5, fill.Green() * 2 / 5, fill.Blue() * 2 / 5);
    radius = 9.0;
    border_width = 2.0;
  }
};

/** How much (0..1) of a pixel is covered by the box fill and by its border. */
struct BoxCoverage {
  double fill;
  double border;
};

BoxCoverage GetBoxCoverage(int x, int y, const wxSize &size,
                           const AisBoxStyle &style) {
  // Signed distance from pixel center to the outline of a rounded rectangle
  double half_w = size.x / 2.0, half_h = size.y / 2.0;
  double radius = std::min({style.radius, half_w, half_h});
  double qx = std::fabs(x + 0.5 - half_w) - (half_w - radius);
  double qy = std::fabs(y + 0.5 - half_h) - (half_h - radius);
  double dist = std::hypot(std::max(qx, 0.0), std::max(qy, 0.0)) +
                std::min(std::max(qx, qy), 0.0) - radius;

  double outer = std::clamp(0.5 - dist, 0.0, 1.0);
  double inner = std::clamp(0.5 - dist - style.border_width, 0.0, 1.0);
  return {inner, outer - inner};
}

/** Blend the box into image, which holds a copy of the chart below it. */
void BlendAisBox(wxImage &image, const AisBoxStyle &style, int opacity) {
  const wxSize size = image.GetSize();
  const int fill[] = {style.fill.Red(), style.fill.Green(), style.fill.Blue()};
  const int border[] = {style.border.Red(), style.border.Green(),
                        style.border.Blue()};
  unsigned char *d = image.GetData();
  for (int y = 0; y < size.y; y++) {
    for (int x = 0; x < size.x; x++, d += 3) {
      BoxCoverage c = GetBoxCoverage(x, y, size, style);
      double fill_alpha = c.fill * opacity / 255.0;
      for (int i = 0; i < 3; i++) {
        d[i] = std::lround(d[i] * (1.0 - fill_alpha - c.border) +
                           fill[i] * fill_alpha + border[i] * c.border);
      }
    }
  }
}

#ifdef ocpnUSE_GL
/**
 * Create RGBA texture data for the box. Image holds the text drawn on a solid
 * style.fill background. Text and border are opaque, the fill is translucent
 * and the area outside the rounded corners is fully transparent.
 */
void MakeAisTexture(const wxImage &image, const AisBoxStyle &style,
                    const wxColour &text, int opacity, unsigned char *rgba) {
  const wxSize size = image.GetSize();
  const int fill[] = {style.fill.Red(), style.fill.Green(), style.fill.Blue()};
  const int border[] = {style.border.Red(), style.border.Green(),
                        style.border.Blue()};
  const int contrast = std::max({std::abs(text.Red() - fill[0]),
                                 std::abs(text.Green() - fill[1]),
                                 std::abs(text.Blue() - fill[2]), 1});
  const unsigned char *d = image.GetData();
  for (int y = 0; y < size.y; y++) {
    for (int x = 0; x < size.x; x++, d += 3, rgba += 4) {
      BoxCoverage c = GetBoxCoverage(x, y, size, style);
      int diff = std::max({std::abs(d[0] - fill[0]), std::abs(d[1] - fill[1]),
                           std::abs(d[2] - fill[2])});
      double ink = std::min(1.0, static_cast<double>(diff) / contrast);
      double fill_alpha = c.fill * (opacity + (255 - opacity) * ink) / 255.0;
      double alpha = fill_alpha + c.border;
      for (int i = 0; i < 3; i++) {
        rgba[i] = alpha > 0.0
                      ? std::lround((d[i] * fill_alpha + border[i] * c.border) /
                                    alpha)
                      : border[i];
      }
      rgba[3] = std::lround(255.0 * std::min(alpha, 1.0));
    }
  }
}
#endif

}  // namespace

BEGIN_EVENT_TABLE(RolloverWin, wxWindow)
EVT_PAINT(RolloverWin::OnPaint)
EVT_TIMER(ROLLOVER_TIMER, RolloverWin::OnTimer)
EVT_MOUSE_EVENTS(RolloverWin::OnMouseEvent)

END_EVENT_TABLE()

// Define a constructor
RolloverWin::RolloverWin(wxWindow *parent, int timeout, bool maincanvas)
    : wxWindow(parent, wxID_ANY, wxPoint(0, 0), wxSize(1, 1), wxNO_BORDER),
      m_bmaincanvas(maincanvas) {
  m_pbm = NULL;

  m_timer_timeout.SetOwner(this, ROLLOVER_TIMER);
  m_timeout_sec = timeout;
  m_mmouse_propogate = 0;
  isActive = false;
  m_plabelFont = NULL;
  m_texture = 0;
  Hide();
}

RolloverWin::~RolloverWin() {
  delete m_pbm;
#ifdef ocpnUSE_GL
  if (g_bopengl) glDeleteTextures(1, &m_texture);
#endif
}
void RolloverWin::OnTimer(wxTimerEvent &event) {
  if (IsActive()) {
    Hide();
    GetParent()->Refresh(true);
    IsActive(false);
  }
}

void RolloverWin::OnMouseEvent(wxMouseEvent &event) {
  //    If directed, send mouse events up the window family tree,
  //    until some parent window does NOT call event.Skip()
  if (m_mmouse_propogate) {
    event.ResumePropagation(m_mmouse_propogate);
    event.Skip();
  }
}

void RolloverWin::SetBitmap(int rollover) {
  const bool ais_box = rollover == AIS_ROLLOVER && m_bmaincanvas;
  const AisBoxStyle ais_style;

  wxMemoryDC mdc;
  delete m_pbm;
  m_pbm = new wxBitmap(m_size.x, m_size.y);
  mdc.SelectObject(*m_pbm);

  mdc.SetBackground(
      wxBrush(ais_box ? ais_style.fill : GetGlobalColor("YELO1")));
  mdc.Clear();
#ifdef ocpnUSE_GL
  bool usegl = g_bopengl && g_texture_rectangle_format;
#else
  bool usegl = false;
#endif

  if (!usegl) {
    if (m_bmaincanvas) {
      wxDC *cdc = new wxScreenDC();
      int cpx = 0, cpy = 0;
      GetParent()->ClientToScreen(&cpx, &cpy);
      mdc.Blit(0, 0, m_size.x, m_size.y, cdc, m_position.x + cpx,
               m_position.y + cpy);
      delete cdc;
    }
  }

  if (ais_box && !usegl) {
    mdc.SelectObject(wxNullBitmap);
    wxImage image = m_pbm->ConvertToImage();
    BlendAisBox(image, ais_style, 172);
    *m_pbm = wxBitmap(image);
    mdc.SelectObject(*m_pbm);
  }

  ocpnDC dc(mdc);

  wxString text;
  double radius = 6.0;
  switch (rollover) {
    case AIS_ROLLOVER:
      text = _("AISRollover");
      break;
    case TC_ROLLOVER:
      text = _("TideCurrentGraphRollover"), radius = 0;
      break;
    default:
    case LEG_ROLLOVER:
      text = _("RouteLegInfoRollover");
      break;
  }

  if (m_bmaincanvas && !ais_box)
    AlphaBlending(dc, 0, 0, m_size.x, m_size.y, radius, GetGlobalColor("YELO1"),
                  172);

  wxColour text_color = FontMgr::Get().GetFontColor(text);
#ifdef __WXOSX__
  text_color = wxColour(0, 0, 0);
#endif
  mdc.SetTextForeground(text_color);

  if (m_plabelFont && m_plabelFont->IsOk()) {
    //    Draw the text
    mdc.SetFont(*m_plabelFont);

    mdc.DrawLabel(m_string, wxRect(0, 0, m_size.x, m_size.y),
                  wxALIGN_CENTRE_HORIZONTAL | wxALIGN_CENTRE_VERTICAL);
  }

  mdc.SelectObject(wxNullBitmap);

  SetSize(m_position.x, m_position.y, m_size.x, m_size.y);

#ifdef ocpnUSE_GL
  if (usegl) {
    if (!m_texture) {
      glGenTextures(1, &m_texture);

      glBindTexture(g_texture_rectangle_format, m_texture);
      glTexParameterf(g_texture_rectangle_format, GL_TEXTURE_MIN_FILTER,
                      GL_NEAREST);
      glTexParameteri(g_texture_rectangle_format, GL_TEXTURE_MAG_FILTER,
                      GL_NEAREST);
      glTexParameteri(g_texture_rectangle_format, GL_TEXTURE_WRAP_S,
                      GL_CLAMP_TO_EDGE);
      glTexParameteri(g_texture_rectangle_format, GL_TEXTURE_WRAP_T,
                      GL_CLAMP_TO_EDGE);

    } else
      glBindTexture(g_texture_rectangle_format, m_texture);

    // make texture data
    wxImage image = m_pbm->ConvertToImage();

    unsigned char *d = image.GetData();
    unsigned char *e = new unsigned char[4 * m_size.x * m_size.y];
    if (ais_box) {
      // Same opacity as the yellow rollovers, see below.
      int opacity = 255 - GetGlobalColor("YELO1").Blue();
      MakeAisTexture(image, ais_style, text_color, opacity, e);
    } else {
      for (int y = 0; y < m_size.y; y++)
        for (int x = 0; x < m_size.x; x++) {
          int i = y * m_size.x + x;
          memcpy(e + 4 * i, d + 3 * i, 3);
          e[4 * i + 3] = 255 - d[3 * i + 2];
        }
    }
    glTexImage2D(g_texture_rectangle_format, 0, GL_RGBA, m_size.x, m_size.y, 0,
                 GL_RGBA, GL_UNSIGNED_BYTE, e);
    delete[] e;
    glDisable(g_texture_rectangle_format);
    glDisable(GL_BLEND);
  }
#endif

  // Retrigger the auto timeout
  if (m_timeout_sec > 0) {
    m_timer_timeout.Start(m_timeout_sec * 1000, wxTIMER_ONE_SHOT);
  }
}

void RolloverWin::OnPaint(wxPaintEvent &event) {
  int width, height;
  GetClientSize(&width, &height);
  wxPaintDC dc(this);

  if (m_string.Len()) {
    wxMemoryDC mdc;
    mdc.SelectObject(*m_pbm);
    dc.Blit(0, 0, width, height, &mdc, 0, 0);
  }
}

void RolloverWin::Draw(ocpnDC &dc) {
  if (!IsActive()) return;
#ifdef ocpnUSE_GL
  if (g_bopengl && m_texture) {
    glEnable(g_texture_rectangle_format);
    glBindTexture(g_texture_rectangle_format, m_texture);
    glEnable(GL_BLEND);

    int x0 = m_position.x, x1 = x0 + m_size.x;
    int y0 = m_position.y, y1 = y0 + m_size.y;
    float tx, ty;
    if (GL_TEXTURE_RECTANGLE_ARB == g_texture_rectangle_format)
      tx = m_size.x, ty = m_size.y;
    else
      tx = ty = 1;

    float coords[8];
    float uv[8];

    // normal uv
    uv[0] = 0;
    uv[1] = 0;
    uv[2] = tx;
    uv[3] = 0;
    uv[4] = tx;
    uv[5] = ty;
    uv[6] = 0;
    uv[7] = ty;

    // pixels
    coords[0] = x0;
    coords[1] = y0;
    coords[2] = x1;
    coords[3] = y0;
    coords[4] = x1;
    coords[5] = y1;
    coords[6] = x0;
    coords[7] = y1;

    auto pCanvas = dynamic_cast<ChartCanvas *>(GetParent());
    if (pCanvas)
      pCanvas->GetglCanvas()->RenderTextures(dc, coords, uv, 4,
                                             pCanvas->GetpVP());

    glDisable(g_texture_rectangle_format);
    glDisable(GL_BLEND);
  } else {
#ifdef __WXOSX__
    // Support MacBook Retina display
    if (g_bopengl) {
      double scale = m_parent->GetContentScaleFactor();
      if (scale > 1) {
        wxImage image = m_pbm->ConvertToImage();
        image.Rescale(image.GetWidth() * scale, image.GetHeight() * scale);
        wxBitmap bmp(image);
        dc.DrawBitmap(bmp, m_position.x, m_position.y, false);
      } else
        dc.DrawBitmap(*m_pbm, m_position.x, m_position.y, false);
    } else
      dc.DrawBitmap(*m_pbm, m_position.x, m_position.y, false);
#else
    dc.DrawBitmap(*m_pbm, m_position.x, m_position.y, false);
#endif
  }

#else
  dc.DrawBitmap(*m_pbm, m_position.x, m_position.y, false);
#endif
}

void RolloverWin::SetBestPosition(int x, int y, int off_x, int off_y,
                                  int rollover, wxSize parent_size) {
  int h, w;

  wxFont *dFont;
  switch (rollover) {
    case AIS_ROLLOVER:
      dFont = FontMgr::Get().GetFont(_("AISRollover"));
      break;

    case TC_ROLLOVER:
      dFont = FontMgr::Get().GetFont(_("TideCurrentGraphRollover"));
      break;

    default:
    case LEG_ROLLOVER:
      dFont = FontMgr::Get().GetFont(_("RouteLegInfoRollover"));
      break;
  }

  int font_size =
      wxMax(8 * g_current_monitor_dip_px_ratio, dFont->GetPointSize());
  font_size /= OCPN_GetWinDIPScaleFactor();

  m_plabelFont = FontMgr::Get().FindOrCreateFont(
      font_size, dFont->GetFamily(), dFont->GetStyle(), dFont->GetWeight(),
      false, dFont->GetFaceName());

  wxSize sizeM;
  if (m_plabelFont && m_plabelFont->IsOk()) {
#ifdef __WXMAC__
    wxScreenDC sdc;
    sdc.SetFont(*m_plabelFont);
    sdc.GetMultiLineTextExtent(m_string, &w, &h, NULL, m_plabelFont);
    sizeM = sdc.GetTextExtent("M");
#else
    wxClientDC cdc(GetParent());
    cdc.SetFont(*m_plabelFont);
    cdc.GetMultiLineTextExtent(m_string, &w, &h, NULL, m_plabelFont);
    sizeM = cdc.GetTextExtent("M");
#endif
  } else {
    w = 10;
    h = 10;
  }

  m_size.x = w + sizeM.x;
  m_size.y = h + sizeM.y;

  m_size *=
      OCPN_GetWinDIPScaleFactor();  // g_BasePlatform->GetDisplayDPIMult(this);

  int xp, yp;
  if ((x + off_x + m_size.x) > parent_size.x) {
    xp = x - (off_x / 2) - m_size.x;
    xp = wxMax(0, xp);
  } else
    xp = x + off_x;

  if ((y + off_y + m_size.y) > parent_size.y) {
    yp = y - (off_y / 2) - m_size.y;
  } else
    yp = y + off_y;

  SetPosition(wxPoint(xp, yp));
}
