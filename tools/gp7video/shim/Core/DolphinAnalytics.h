// SPDX-License-Identifier: GPL-2.0-or-later
// Stand-in for Dolphin's analytics: nothing is reported.
#pragma once

#include "Common/Analytics.h"
#include "Common/CommonTypes.h"

enum class GameQuirk
{
  UsesDVDLowStopLaser,
  UsesDVDLowOffset,
  UsesDVDLowReadDiskBCA,
  UsesDVDLowRequestDiscStatus,
  UsesDVDLowRequestRetryNumber,
  UsesDVDLowSerMeasControl,
  UsesDifferentPartitionCommand,
  UsesDIInterruptMaskCommand,
  MismatchedGPUTexGensBetweenXFAndBP,
  MismatchedGPUColorsBetweenXFAndBP,
  UsesUncommonWDMode,
  UsesWDUnimplementedIOCtl,
  UsesUnknownBPCommand,
  UsesUnknownCPCommand,
  UsesUnknownXFCommand,
  UsesMaybeInvalidCPCommand,
  UsesCPPerfCommand,
  UsesUnimplementedAXCommand,
  UsesAXInitialTimeDelay,
  UsesAXWiimoteLowPass,
  UsesAXWiimoteBiquad,
  SetsXFClipDisableBit0,
  SetsXFClipDisableBit1,
  SetsXFClipDisableBit2,
  MismatchedGPUColorsBetweenCPAndXF,
  MismatchedGPUNormalsBetweenCPAndXF,
  MismatchedGPUTexCoordsBetweenCPAndXF,
  MismatchedGPUMatrixIndicesBetweenCPAndXF,
  ReadsBoundingBox,
  InvalidPositionComponentFormat,
  InvalidNormalComponentFormat,
  InvalidTextureCoordinateComponentFormat,
  InvalidColorComponentFormat,
  Count,
};

class DolphinAnalytics
{
public:
  static DolphinAnalytics& Instance()
  {
    static DolphinAnalytics instance;
    return instance;
  }

  struct PerformanceSample
  {
    double speed_ratio;
    int num_prims;
    int num_draw_calls;
  };

  const Common::AnalyticsReportBuilder& BaseBuilder() const { return m_base_builder; }
  template <typename T>
  void Send(T)
  {
  }

  void ReportGameQuirk(GameQuirk) {}
  void ReportPerformanceInfo(PerformanceSample) {}

private:
  Common::AnalyticsReportBuilder m_base_builder;
};
