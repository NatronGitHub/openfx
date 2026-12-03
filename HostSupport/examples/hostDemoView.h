// Copyright OpenFX and contributors to the OpenFX project.
// SPDX-License-Identifier: BSD-3-Clause
#ifndef HOST_DEMO_VIEW_H
#define HOST_DEMO_VIEW_H

#include <string>

namespace MyHost {

  /// a view that hostDemo renders (Nuke/Vegas extension builds)
  struct View {
    std::string name;   ///< getViewName()
    std::string suffix; ///< of the output file names, after the time: "l", "r", "" or the --views name
    double width = 0.;  ///< --views name:WxH: the canonical size of the inputs' RoD in this view (0: 768x576)
    double height = 0.;
  };

  /// the most views of --views (each gets its own colour in the default pattern)
  constexpr int kMaxViews = 7;

  /// the largest W and H of --views name:WxH
  constexpr int kMaxViewSize = 1000000;

}

#endif // HOST_DEMO_VIEW_H
