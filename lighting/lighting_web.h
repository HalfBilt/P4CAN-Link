#pragma once
static String lightingStatsJson(){
  const uint32_t now=millis();
  portENTER_CRITICAL(&lightingSettingsMux);
  const bool permission=lightingPermission,running=lightingState.run.running;
  const uint8_t brakeMode=lightingBrakeMode;
  const bool strobeGesture=lightingStrobeGesture,strobeActive=lightingState.hs2.armed;
  const uint8_t pilotMode=lightingPilotMode;
  const bool reverseRearFog=lightingReverseRearFog;
  const bool hornFlash=lightingHornFlash;
  const bool hornActive=lightingState.horn.active;
  const bool rearFogBurstActive=lightingState.rearFogBurstEdges>0u;
  const bool rearFogLampOn=lightingState.rearFogLampOn&&lightingAgeOkPure(now,lightingState.rearFogLampMs,2000u);
  const bool rearFogTemplateReady=lightingState.vcCtrl.valid;
  const bool highBeamTemplateReady=lightingState.stalk.valid&&lightingAgeOkPure(now,lightingState.stalk.ms,1000u);
  const uint16_t strobeHalfMs=lightingStrobeHalfMs;
  const uint8_t strobePulls=lightingStrobePulls;
  const uint16_t strobeMaxSec=lightingStrobeMaxSec;
  const uint32_t ok=lightingTxOk,fail=lightingTxFail;
  portEXIT_CRITICAL(&lightingSettingsMux);
  String json;JsonWriterArduino jw(json);jw.boolean("ok",true);jw.boolean("apForcedHighBeam",permission);
  jw.u32("dynamicBrakeMode",brakeMode);jw.boolean("running",running);jw.boolean("apActive",lightingApSnapshot(now));
  jw.boolean("stalkSupported",activeTurnSignalVariant==TURN_SIGNAL_STALK);
  jw.boolean("bodyTxSupported",P4_LIGHTING_BODY_TX_SUPPORTED());
  jw.boolean("strobeGesture",strobeGesture);
  jw.boolean("strobeActive",strobeActive);
  jw.u32("strobeHalfMs",strobeHalfMs);
  jw.u32("strobePulls",strobePulls);
  jw.u32("strobeMaxSec",strobeMaxSec);
  jw.u32("pilotMode",pilotMode);
  jw.boolean("reverseRearFog",reverseRearFog);
  jw.boolean("hornFlash",hornFlash);
  jw.boolean("hornActive",hornActive);
  jw.boolean("rearFogBurstActive",rearFogBurstActive);
  jw.boolean("rearFogLampOn",rearFogLampOn);
  jw.boolean("rearFogTemplateReady",rearFogTemplateReady);
  jw.boolean("highBeamTemplateReady",highBeamTemplateReady);
  jw.u32("txOk",ok);jw.u32("txFail",fail);
  jw.finish();return json;
}
static void httpLightingStats(){ server.send(200,"application/json",lightingStatsJson()); }
static void httpLightingUpdate(){
  portENTER_CRITICAL(&lightingSettingsMux);
  bool permission=lightingPermission;
  uint8_t mode=lightingBrakeMode;
  bool strobeGesture=lightingStrobeGesture;
  uint8_t pilotMode=lightingPilotMode;
  bool reverseRearFog=lightingReverseRearFog;
  bool hornFlash=lightingHornFlash;
  uint16_t strobeHalfMs=lightingStrobeHalfMs;
  uint8_t strobePulls=lightingStrobePulls;
  uint16_t strobeMaxSec=lightingStrobeMaxSec;
  portEXIT_CRITICAL(&lightingSettingsMux);
  const bool hasAp=server.hasArg("apForcedHighBeam");
  const bool hasBrake=server.hasArg("dynamicBrakeMode");
  const bool hasStrobeGesture=server.hasArg("strobeGesture");
  const bool hasStrobeActive=server.hasArg("strobeActive");
  const bool hasStrobeHalfMs=server.hasArg("strobeHalfMs");
  const bool hasStrobePulls=server.hasArg("strobePulls");
  const bool hasStrobeMaxSec=server.hasArg("strobeMaxSec");
  const bool hasPilotMode=server.hasArg("pilotMode");
  const bool hasRevFog=server.hasArg("reverseRearFog");
  const bool hasHornFlash=server.hasArg("hornFlash");
  const bool hasBurst=server.hasArg("rearFogBurst");
  if(!hasAp&&!hasBrake&&!hasStrobeGesture&&!hasStrobeActive&&!hasStrobeHalfMs&&!hasStrobePulls&&!hasStrobeMaxSec&&!hasPilotMode&&!hasRevFog&&!hasHornFlash&&!hasBurst){
    server.send(400,"application/json","{\"error\":\"no-setting\"}");return;
  }
  if(hasAp&&!httpBoolArg("apForcedHighBeam",permission)){server.send(400,"application/json","{\"error\":\"invalid-permission\"}");return;}
  if(hasBrake){
    const String value=server.arg("dynamicBrakeMode");
    if(value!="0"&&value!="1"&&value!="2"){server.send(400,"application/json","{\"error\":\"invalid-brake-mode\"}");return;}
    mode=(uint8_t)value.toInt();
  }
  if(hasStrobeGesture&&!httpBoolArg("strobeGesture",strobeGesture)){server.send(400,"application/json","{\"error\":\"invalid-strobe-gesture\"}");return;}
  bool strobeActiveReq=false;
  if(hasStrobeActive&&!httpBoolArg("strobeActive",strobeActiveReq)){server.send(400,"application/json","{\"error\":\"invalid-strobe-active\"}");return;}
  if(hasStrobeHalfMs){
    const long v=server.arg("strobeHalfMs").toInt();
    if(v<(long)LIGHTING_HS2_HOLD_MIN_MS||v>(long)LIGHTING_HS2_HOLD_MAX_MS){server.send(400,"application/json","{\"error\":\"invalid-strobe-half-ms\"}");return;}
    strobeHalfMs=(uint16_t)v;
  }
  if(hasStrobePulls){
    const long v=server.arg("strobePulls").toInt();
    if(v<(long)LIGHTING_HS_PULLS_MIN||v>(long)LIGHTING_HS_PULLS_MAX){server.send(400,"application/json","{\"error\":\"invalid-strobe-pulls\"}");return;}
    strobePulls=(uint8_t)v;
  }
  if(hasStrobeMaxSec){
    const long v=server.arg("strobeMaxSec").toInt();
    if(v!=0&&(v<(long)LIGHTING_HS_MAX_SEC_MIN||v>(long)LIGHTING_HS_MAX_SEC_LIMIT)){server.send(400,"application/json","{\"error\":\"invalid-strobe-max-sec\"}");return;}
    strobeMaxSec=(uint16_t)v;
  }
  if(hasPilotMode){
    const String value=server.arg("pilotMode");
    if(value!="0"&&value!="1"&&value!="2"&&value!="3"){server.send(400,"application/json","{\"error\":\"invalid-pilot-mode\"}");return;}
    pilotMode=(uint8_t)value.toInt();
  }
  if(hasRevFog&&!httpBoolArg("reverseRearFog",reverseRearFog)){server.send(400,"application/json","{\"error\":\"invalid-reverse-rear-fog\"}");return;}
  if(hasHornFlash&&!httpBoolArg("hornFlash",hornFlash)){server.send(400,"application/json","{\"error\":\"invalid-horn-flash\"}");return;}
  bool burstReq=false;
  if(hasBurst&&!httpBoolArg("rearFogBurst",burstReq)){server.send(400,"application/json","{\"error\":\"invalid-rear-fog-burst\"}");return;}
  if((hasAp&&permission||hasStrobeGesture&&strobeGesture||hasStrobeActive&&strobeActiveReq)&&activeTurnSignalVariant!=TURN_SIGNAL_STALK){
    server.send(409,"application/json","{\"error\":\"stalk-required\"}");return;
  }
  if((hasStrobeGesture||hasStrobeActive||hasPilotMode||hasRevFog||hasHornFlash||hasBurst)&&!P4_LIGHTING_BODY_TX_SUPPORTED()){
    server.send(409,"application/json","{\"error\":\"body-tx-unsupported\"}");return;
  }
  if(hasAp||hasBrake||hasStrobeGesture||hasPilotMode||hasRevFog||hasHornFlash){
    if(!lightingSettingsSaveAll(permission,mode,strobeGesture,pilotMode,reverseRearFog,hornFlash)){server.send(503,"application/json","{\"error\":\"save-failed-or-busy\"}");return;}
  }
  if(hasStrobeHalfMs||hasStrobePulls||hasStrobeMaxSec){
    if(!lightingStrobeParamsSave(strobeHalfMs,strobePulls,strobeMaxSec)){server.send(503,"application/json","{\"error\":\"save-failed-or-busy\"}");return;}
  }
  if(hasStrobeActive&&!lightingSetStrobeActive(strobeActiveReq)){
    server.send(409,"application/json","{\"error\":\"stalk-required\"}");return;
  }
  if(hasBurst&&burstReq&&!lightingTriggerRearFogBurst()){
    server.send(409,"application/json","{\"error\":\"body-tx-unsupported\"}");return;
  }
  if(server.hasArg("fast")) server.send(200,"application/json","{\"ok\":true}");
  else httpLightingStats();
}
