export type GeoCloudEventMap = {
  connected: { sessionId: string };
  disconnected: { reason: string };
  framePresented: { presentedFrameId: number };
  cameraChanged: Record<string, unknown>;
  layerAdded: Record<string, unknown>;
  layerRemoved: Record<string, unknown>;
  layerChanged: Record<string, unknown>;
  picked: Record<string, unknown>;
  qualityChanged: Record<string, unknown>;
  imageryCredit: Record<string, unknown>;
  performanceUpdated: Record<string, unknown>;
  error: { error: Error };
};

export type GeoCloudEventName = keyof GeoCloudEventMap;
