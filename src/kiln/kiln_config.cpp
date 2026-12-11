#include "kiln_config.h"
#include <string.h>
#include <stdlib.h>
#include <ctype.h>

static bool is_ws(char c){ return c==' ' || c=='\t' || c=='\r' || c=='\n'; }

// copy [b,e) trimmed into out; false if empty or too long
static bool copy_trim(const char *b, const char *e, char *out, size_t len){
  while(b<e && is_ws(*b)) b++;
  while(e>b && is_ws(e[-1])) e--;
  size_t n=(size_t)(e-b);
  if(!n || n+1>len) return false;
  memcpy(out,b,n);
  out[n]=0;
  return true;
}

bool split_conf_line(const char *line, char *key, size_t key_len, char *val, size_t val_len){
  const char *b=line;
  while(*b && is_ws(*b)) b++;
  if(!*b || *b=='#') return false;
  const char *e=b+strlen(b);
  for(const char *p=b+1; *p; p++){                 // comment: whitespace followed by '#'
    if(*p=='#' && is_ws(p[-1])){ e=p; break; }
  }
  const char *eq=(const char *)memchr(b,'=',(size_t)(e-b));
  if(!eq) return false;
  return copy_trim(b,eq,key,key_len) && copy_trim(eq+1,e,val,val_len);
}

bool parse_int_strict(const char *s, long *out){
  const char *p=s;
  bool neg=false;
  if(*p=='+' || *p=='-'){ neg=(*p=='-'); p++; }
  if(!*p) return false;
  long long n=0;
  for(; *p; p++){
    if(!isdigit((unsigned char)*p)) return false;
    n=n*10+(*p-'0');
    if(n>2147483647LL) return false;
  }
  *out=(long)(neg ? -n : n);
  return true;
}

bool parse_float_strict(const char *s, double *out){
  const char *p=s;
  if(*p=='+' || *p=='-') p++;
  int digits=0, dots=0;
  for(; *p; p++){
    if(isdigit((unsigned char)*p)) digits++;
    else if(*p=='.') dots++;
    else return false;
  }
  if(!digits || dots>1 || p-s>20) return false;
  *out=strtod(s,NULL);
  return true;
}

// exactly three numbers of the given widths separated by any of seps
static bool parse3(const char *s, const char *seps, int w0, int *a, int *b, int *c){
  int *outs[3]={a,b,c};
  int widths[3]={w0,2,2};
  const char *p=s;
  for(int i=0;i<3;i++){
    int n=0, k=0;
    while(isdigit((unsigned char)*p)){ n=n*10+(*p-'0'); p++; if(++k>widths[i]) return false; }
    if(!k) return false;
    *outs[i]=n;
    if(i<2){
      if(!*p || !strchr(seps,*p)) return false;
      p++;
    }
  }
  return *p==0;
}

bool parse_date(const char *s, int *y, int *m, int *d){
  int a,b,c;
  if(!parse3(s,"-.:/",4,&a,&b,&c)) return false;
  if(a<1970 || a>2099 || b<1 || b>12 || c<1 || c>31) return false;
  *y=a; *m=b; *d=c;
  return true;
}

bool parse_time(const char *s, int *h, int *mi, int *sec){
  int a,b,c;
  if(!parse3(s,":.-",2,&a,&b,&c)) return false;
  if(a>23 || b>59 || c>59) return false;
  *h=a; *mi=b; *sec=c;
  return true;
}
