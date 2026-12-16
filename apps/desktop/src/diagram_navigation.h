// Spatial navigation shared by the controller diagram and its headless tests.
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <cstddef>
#include <vector>

#include <replaynes/frontend.h>

namespace rnl {
// hubs (optional, one per center): a stick's arrows and its click share the click's index (the click
// itself too), -1 elsewhere. Moving into a stick from outside lands on its click (L3 / R3, drawn in the
// middle of the arrows, else reachable only from its own arrows); its arrows are a step from there.
// spans (optional, one per center): a row's width (Kind, Player Order), 0 for the picture's buttons.
template<class Point>
int diagramFocusNext(const std::vector<Point>& centers, int focus, int dx, int dy, const std::vector<int>* hubs = nullptr,
                     const std::vector<float>* spans = nullptr) {
  // The rule is the shared one (rnf_diagram_focus_next), as the iPhone / Mac apps use it.
  std::vector<double> xs, ys;
  xs.reserve(centers.size()), ys.reserve(centers.size());
  for (const auto& c : centers) xs.push_back(double(c.x)), ys.push_back(double(c.y));
  const int* h = hubs && hubs->size() == centers.size() ? hubs->data() : nullptr;
  std::vector<double> w;
  if (spans && spans->size() == centers.size()) w.assign(spans->begin(), spans->end());
  const int next = rnf_diagram_focus_next(xs.data(), ys.data(), w.empty() ? nullptr : w.data(), h, centers.size(), focus, dx, dy);
  return next < 0 ? focus : next;
}
}  // namespace rnl
