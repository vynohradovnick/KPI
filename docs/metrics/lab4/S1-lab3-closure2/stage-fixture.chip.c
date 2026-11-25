#include "wokwi-api.h"
#include <stdint.h>
#include <stdbool.h>

/* StageCue test inputs only. This is not a full MPU-6050 electrical model. */
typedef struct {
    pin_t pir,adc,tilt_mark,sda,sda_force,flash;
    uint32_t ms,mode,flash_until;
    uint8_t reg;
    bool pointer,tilted,nack,forced_low;
} Fixture;
static Fixture fixture;

static void flash_edge(void *user,pin_t pin,uint32_t value)
{
    (void)pin;
    Fixture *f=user;
    if (f->mode==5 && value) {
        f->flash_until=f->ms+100;
        pin_write(f->pir,1);
    }
}

static void motion_words(Fixture *f,int16_t words[7])
{
    if (f->mode!=3 && f->mode!=6) { words[0]=f->tilted?8192:0; return; }
    unsigned test=(f->ms/4000)%24;
    if (f->ms%4000<1000 || f->ms%4000>=2000) return;
    unsigned axis=(test/2)%6;
    bool outside=(test&1U)==0;
    if (axis<2) {
        words[axis]=(test/12)?-(outside?4244:4228):(outside?4244:4228);
    } else if (axis==2) {
        words[2]=(test/12)?(outside?18858:18842):(outside?13911:13927);
    } else {
        words[axis+1]=(test/12)?-(outside?5241:5240):(outside?5241:5240);
    }
}

static bool connect(void *user,uint32_t address,bool read)
{
    Fixture *f=user;
    if (!read) f->pointer=true;
    return address==0x68 && !f->nack;
}
static bool write_byte(void *user,uint8_t byte)
{
    Fixture *f=user;
    if (f->pointer) { f->reg=byte; f->pointer=false; }
    else ++f->reg;
    return true;
}
static uint8_t read_byte(void *user)
{
    Fixture *f=user; uint8_t reg=f->reg++;
    if (reg==0x75) return 0x68;
    if (reg>=0x3b && reg<=0x48) {
        unsigned index=reg-0x3b;
        int16_t words[7]={0,0,16384,0,0,0,0};
        motion_words(f,words);
        uint16_t word=(uint16_t)words[index/2];
        return (index&1U)?word&255:word>>8;
    }
    return 0;
}
static void tick(void *user)
{
    Fixture *f=user; f->ms+=5;
    uint32_t t=f->ms;
    bool pir=false;
    uint16_t raw=1000;
    f->nack=false; f->tilted=false;
    if (f->mode==1) {
        pir=(t>=2000 && t<2005)||(t>=5000 && t<5100)||
            (t>=10000 && t<10100)||(t>=12000 && t<35000);
        raw=t>=6000 && t<10000?2500:t>=10000 && t<12000?1600:1000;
        if (t>=14000 && t<14050) raw=3000;
        f->tilted=(t%4000>=1000 && t%4000<2000);
    } else if (f->mode==2) {
        pir=t%2000>=1000 && t%2000<1100;
        f->nack=t<2000 || (t>=10000 && t<30000);
        bool force=t>=45000 && t<65000;
        if (force!=f->forced_low) {
            pin_mode(f->sda_force,force?OUTPUT_LOW:INPUT);
            f->forced_low=force;
        }
    } else if (f->mode==3) {
        pir=t%10000>=500 && t%10000<700;
        if (t%96000>=10500 && t%96000<24500 && t%500<100) pir=true;
        f->tilted=(t%4000>=1000 && t%4000<2000 && ((t/4000)%2)==0);
    } else if (f->mode==6) {
        pir=t%20000>=1000 && t%20000<1200;
        f->tilted=(t%4000>=1000 && t%4000<2000 && ((t/4000)%2)==0);
        raw=t%60000>=20000 && t%60000<40000?2500:1000;
        f->nack=t>=300000 && t%20000>=500 && t%20000<2000;
    } else if (f->mode==4) {
        raw=2500;
        pir=t%20000>=1250 && t%20000<1450;
    } else if (f->mode==5) {
        pir=t<f->flash_until;
    } else {
        pir=t%4000>=1000 && t%4000<1200;
        f->tilted=t%4000>=2000 && t%4000<3000;
    }
    pin_write(f->pir,pir);
    pin_write(f->tilt_mark,f->tilted);
    /* Wokwi's documented normalized virtual ADC reference is 5 V. */
    pin_dac_write(f->adc,5.0f*(float)raw/4095.0f);
}
void chip_init(void)
{
    Fixture *f=&fixture;
    f->mode=attr_read(attr_init("mode",1));
    f->pir=pin_init("PIR",OUTPUT_LOW); f->adc=pin_init("ADC",ANALOG);
    f->tilt_mark=pin_init("TILT",OUTPUT_LOW);
    f->sda=pin_init("SDA",INPUT_PULLUP);
    f->sda_force=pin_init("SDA_FORCE",INPUT);
    f->flash=pin_init("FLASH",INPUT);
    if (f->mode==5) {
        pin_watch_config_t watch={.user_data=f,.edge=RISING,.pin_change=flash_edge};
        pin_watch(f->flash,&watch);
    }
    i2c_config_t i2c={.address=0x68,.scl=pin_init("SCL",INPUT_PULLUP),.sda=f->sda,
        .connect=connect,.read=read_byte,.write=write_byte,.user_data=f};
    i2c_init(&i2c);
    timer_config_t config={.callback=tick,.user_data=f};
    timer_t timer=timer_init(&config);
    pin_dac_write(f->adc,5.0f*1000.0f/4095.0f);
    timer_start(timer,5000,true);
}
