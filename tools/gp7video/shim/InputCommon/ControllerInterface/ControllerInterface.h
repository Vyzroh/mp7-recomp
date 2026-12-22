// SPDX-License-Identifier: GPL-2.0-or-later
// Stand-in for Dolphin's controller interface: the presenter only passes an aspect hint.
#pragma once

class ControllerInterface
{
public:
  void SetAspectRatioAdjustment(float ratio) { m_aspect_ratio_adjustment = ratio; }
  float GetAspectRatioAdjustment() const { return m_aspect_ratio_adjustment; }

private:
  float m_aspect_ratio_adjustment = 1.0f;
};

extern ControllerInterface g_controller_interface;
