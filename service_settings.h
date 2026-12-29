#pragma once
static portMUX_TYPE serviceSettingsMux=portMUX_INITIALIZER_UNLOCKED;

enum ChinaRestoreMode : uint8_t {
  CHINA_RESTORE_MODE_0X1B   = 0u, // (b0 & 0xC0) | 0x1B -> autopilot=3, autopilotBase=3 (default)
  CHINA_RESTORE_MODE_0X12   = 1u, // (b0 & 0xC0) | 0x12 -> autopilot=2, autopilotBase=2
  CHINA_RESTORE_MODE_LOW3_3 = 2u, // (b0 & 0xF8) | 0x03 -> autopilot=3, preserve autopilotBase
  CHINA_RESTORE_MODE_LOW3_2 = 3u, // (b0 & 0xF8) | 0x02 -> autopilot=2, preserve autopilotBase
  CHINA_RESTORE_MODE_COUNT  = 4u
};

static inline uint8_t chinaRestoreSanitizeMode(uint8_t mode){
  return mode<CHINA_RESTORE_MODE_COUNT?mode:CHINA_RESTORE_MODE_0X1B;
}
static inline uint8_t chinaRestorePatchByte0(uint8_t raw0,uint8_t mode){
  switch(chinaRestoreSanitizeMode(mode)){
    case CHINA_RESTORE_MODE_0X12:   return (uint8_t)((raw0&0xC0u)|0x12u);
    case CHINA_RESTORE_MODE_LOW3_3: return (uint8_t)((raw0&0xF8u)|0x03u);
    case CHINA_RESTORE_MODE_LOW3_2: return (uint8_t)((raw0&0xF8u)|0x02u);
    case CHINA_RESTORE_MODE_0X1B:
    default:                        return (uint8_t)((raw0&0xC0u)|0x1Bu);
  }
}
static inline const char* chinaRestoreModeName(uint8_t mode){
  switch(chinaRestoreSanitizeMode(mode)){
    case CHINA_RESTORE_MODE_0X12:   return "0x12";
    case CHINA_RESTORE_MODE_LOW3_3: return "low3=3";
    case CHINA_RESTORE_MODE_LOW3_2: return "low3=2";
    case CHINA_RESTORE_MODE_0X1B:
    default:                        return "0x1B";
  }
}

static constexpr uint8_t CHINA_RESTORE_LOG_CAP=64u;
struct ChinaRestoreLogEntry {
  uint32_t ms;
  uint8_t  dlc;
  uint8_t  mode;
  uint8_t  flags; // bit0=echoed, bit1=tx1Ok, bit2=tx2Ok, bit3=barrierBusy
  uint8_t  raw[8];
  uint8_t  tx[8];
};

static bool chinaRestoreEnabled=false;
static uint8_t chinaRestoreMode=CHINA_RESTORE_MODE_0X1B;
static uint32_t chinaRestoreTxOk=0,chinaRestoreTxFail=0;
static uint32_t chinaRestoreRxCount=0;
static bool chinaRestoreLastRawValid=false,chinaRestoreLastTxValid=false;
static uint8_t chinaRestoreLastDlc=0,chinaRestoreLastTxDlc=0;
static uint32_t chinaRestoreLastMs=0;
static uint8_t chinaRestoreLastRaw[8]={};
static uint8_t chinaRestoreLastTx[8]={};
static ChinaRestoreLogEntry chinaRestoreLog[CHINA_RESTORE_LOG_CAP]={};
static uint8_t chinaRestoreLogHead=0,chinaRestoreLogCount=0;
static uint32_t chinaRestoreLogTotal=0;

static void serviceSettingsLoad(){
  Preferences p;
  if(p.begin("features",true)){
    const bool en=p.getBool("chinaRestore",false);
    const uint8_t mode=chinaRestoreSanitizeMode(p.getUChar("crMode",CHINA_RESTORE_MODE_0X1B));
    p.end();
    portENTER_CRITICAL(&serviceSettingsMux);
    chinaRestoreEnabled=en;
    chinaRestoreMode=mode;
    portEXIT_CRITICAL(&serviceSettingsMux);
  }
}
static bool serviceSettingsSetRestore(bool enabled){
  bool saved=false;
  {
    UltraStorageGuard guard;
    if(!guard)return false;
    if(!canTxBarrierMutex||xSemaphoreTake(canTxBarrierMutex,pdMS_TO_TICKS(100))!=pdTRUE)return false;
    Preferences p;
    if(p.begin("features",false)){saved=p.putBool("chinaRestore",enabled)==sizeof(bool);p.end();}
    if(saved){portENTER_CRITICAL(&serviceSettingsMux);chinaRestoreEnabled=enabled;portEXIT_CRITICAL(&serviceSettingsMux);}
    xSemaphoreGive(canTxBarrierMutex);
  }
  if(saved)ultraFastBootInvalidate();
  return saved;
}
static bool serviceSettingsSetMode(uint8_t requestedMode){
  const uint8_t mode=chinaRestoreSanitizeMode(requestedMode);
  bool saved=false;
  {
    UltraStorageGuard guard;
    if(!guard)return false;
    if(!canTxBarrierMutex||xSemaphoreTake(canTxBarrierMutex,pdMS_TO_TICKS(100))!=pdTRUE)return false;
    Preferences p;
    if(p.begin("features",false)){saved=p.putUChar("crMode",mode)==sizeof(uint8_t);p.end();}
    if(saved){
      portENTER_CRITICAL(&serviceSettingsMux);
      chinaRestoreMode=mode;
      portEXIT_CRITICAL(&serviceSettingsMux);
    }
    xSemaphoreGive(canTxBarrierMutex);
  }
  if(saved)ultraFastBootInvalidate();
  return saved;
}
// Park-only safety gate for 0x339 Service Mode entry.
static inline bool serviceSettingsIsParked(uint32_t now){
  uint8_t gearRaw=TESLA_GEAR_INVALID;
  portENTER_CRITICAL(&stateMux);
  const bool valid=r79FreshGearRawLocked(now,gearRaw);
  portEXIT_CRITICAL(&stateMux);
  return valid&&gearRaw==TESLA_GEAR_P;
}
// One enqueue attempt per explicit click; strictly Park-only, no saved entry request or retry.
static esp_err_t serviceSettingsEnter(){
  if(!serviceSettingsIsParked((uint32_t)millis()))return ESP_ERR_INVALID_STATE;
  const uint32_t epoch=canTxEpochSnapshot();
  if(!canTxBarrierMutex||xSemaphoreTake(canTxBarrierMutex,pdMS_TO_TICKS(100))!=pdTRUE)return ESP_ERR_INVALID_STATE;
  esp_err_t err=ESP_ERR_INVALID_STATE;
  if(!canTxAdministrativeHold&&!canUsbPassive()&&p4CanAllRunning()&&epoch!=0u&&epoch==canTxBarrierState.epoch&&(p4CanBusB()!=P4_BODY||twaiNonSummonAdmissionOpen())){
    CanFrame out;out.bus=P4_BODY;out.can_id=0x339u;out.can_dlc=8;memset(out.data,0,sizeof(out.data));out.data[5]=0x80u;
    err=p4CanSendFrame(&out);
  }
  xSemaphoreGive(canTxBarrierMutex);return err;
}
// Model3/Y 0x331: DAS_autopilot bits0..2, DAS_autopilotBase bits3..5.
// Aligned with Tesla-P4CAN-Ultra: direct P4_CHASSIS double-echo without p4CanAllRunning().
static void chinaRestoreEcho(uint8_t bus,uint32_t id,uint8_t dlc,const uint8_t *data,uint32_t epoch,uint32_t ms){
  if(bus!=P4_CHASSIS||id!=0x331u||dlc<1u||dlc>8u||!data)return;
  portENTER_CRITICAL(&serviceSettingsMux);
  const bool enabled=chinaRestoreEnabled;
  const uint8_t mode=chinaRestoreMode;
  portEXIT_CRITICAL(&serviceSettingsMux);

  uint8_t patched[8]={};
  memcpy(patched,data,dlc);
  patched[0]=chinaRestorePatchByte0(data[0],mode);

  uint8_t flags=0u;
  uint32_t addOk=0u,addFail=0u;
  if(enabled && !activeProfileIsYl()){
    if(canTxBarrierMutex&&xSemaphoreTake(canTxBarrierMutex,pdMS_TO_TICKS(2))==pdTRUE){
      if(!canTxAdministrativeHold&&!canUsbPassive()&&p4CanHandles[P4_CHASSIS]&&p4CanOnline[P4_CHASSIS]&&epoch!=0u&&epoch==canTxBarrierState.epoch&&(uint32_t)((uint32_t)millis()-ms)<=100u&&(bus!=p4CanBusB()||twaiNonSummonAdmissionOpen())){
        twai_message_t out={};
        out.identifier=id;out.extd=0;out.rtr=0;out.data_length_code=dlc;
        memcpy(out.data,patched,dlc);
        const esp_err_t err1=twai_transmit_v2(p4CanHandles[P4_CHASSIS],&out,pdMS_TO_TICKS(1));
        const esp_err_t err2=twai_transmit_v2(p4CanHandles[P4_CHASSIS],&out,pdMS_TO_TICKS(1));
        flags=0x01u|(err1==ESP_OK?0x02u:0u)|(err2==ESP_OK?0x04u:0u);
        if(err1==ESP_OK){addOk++;__atomic_add_fetch(&p4CanTxAccepted[P4_CHASSIS],1U,__ATOMIC_RELAXED);}
        else{addFail++;__atomic_add_fetch(&p4CanTxRejected[P4_CHASSIS],1U,__ATOMIC_RELAXED);}
        if(err2==ESP_OK){addOk++;__atomic_add_fetch(&p4CanTxAccepted[P4_CHASSIS],1U,__ATOMIC_RELAXED);}
        else{addFail++;__atomic_add_fetch(&p4CanTxRejected[P4_CHASSIS],1U,__ATOMIC_RELAXED);}
      }
      xSemaphoreGive(canTxBarrierMutex);
    }else{
      flags=0x08u; // barrier busy
    }
  }

  portENTER_CRITICAL(&serviceSettingsMux);
  chinaRestoreRxCount++;
  chinaRestoreTxOk+=addOk;
  chinaRestoreTxFail+=addFail;
  chinaRestoreLastRawValid=true;
  chinaRestoreLastDlc=dlc;
  chinaRestoreLastMs=ms;
  memcpy(chinaRestoreLastRaw,data,dlc);
  if(flags&0x01u){
    chinaRestoreLastTxValid=true;
    chinaRestoreLastTxDlc=dlc;
    memcpy(chinaRestoreLastTx,patched,dlc);
  }
  ChinaRestoreLogEntry &slot=chinaRestoreLog[chinaRestoreLogHead];
  slot.ms=ms;
  slot.dlc=dlc;
  slot.mode=mode;
  slot.flags=flags;
  memset(slot.raw,0,sizeof(slot.raw));
  memset(slot.tx,0,sizeof(slot.tx));
  memcpy(slot.raw,data,dlc);
  if(flags&0x01u)memcpy(slot.tx,patched,dlc);
  chinaRestoreLogHead=(uint8_t)((chinaRestoreLogHead+1u)%CHINA_RESTORE_LOG_CAP);
  if(chinaRestoreLogCount<CHINA_RESTORE_LOG_CAP)chinaRestoreLogCount++;
  chinaRestoreLogTotal++;
  portEXIT_CRITICAL(&serviceSettingsMux);
}
