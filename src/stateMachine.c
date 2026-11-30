#include "stateMachine.h"
#if defined(SM_BUFFER_FULL) || defined(SM_BUFFER_PART) || defined(SM_BUFFER_TINY) || defined(ST_BUFFER_FULL) || defined(ST_BUFFER_PART) || defined(ST_BUFFER_TINY)
#include "string.h"
#endif
/* 池内单元按 4 字节对齐：池里既放 uint32_t 数组（enterCounterOf），也放 smUnit_t 等结构。
 * 不要用 sizeof(void*) 做对齐粒度 —— C51 的通用指针是 3 字节、不是 2 的幂，
 * (((size) + 3 - 1) & ~(3 - 1)) 算出来的掩码是错的。 */
#define DMEM_ALIGN_SIZE ((size_t)4)
#define DMEM_ALIGN_UP(size) (((size) + DMEM_ALIGN_SIZE - 1u) & ~(DMEM_ALIGN_SIZE - 1u))

/**
 * 这里会预先在静态存储区上申请一块指定大小的内存空间，用于满足后续状态机的内存需求
 * 注意：bufferUsed 与 DMEMORY 的声明顺序不要调整 —— 用来避免 DMEMORY 落到 X:0x0000，
 *       否则后文用 0 判空时，会把成功申请到的第一块内存误判为申请失败。
 *
 * 注意：bufferUsed 必须留在 edata（不挂 SM_MEM）。
 *       xdata 变量在启动阶段不会被初始化（C251 没有 xdata 的启动初始化代码），
 *       写成 "static size_t SM_MEM bufferUsed = 0" 时那个 =0 会被静默丢弃，
 *       计数器初值是上电时的随机值；DynMemGet 拿它算剩余空间，直接判成"池已满"，
 *       fsm_init 随后走 while(1) 死等 —— 表现就是刷完黑屏、毫无反应。
 *       edata 由启动代码统一清零，这个计数器本来就该待在这里。
 * DMEMORY 不再写 "= {0}"：对 xdata 而言这句话同样不生效，留着只会误导；池内容都是先写后读。
 */
static size_t bufferUsed = 0;                    // 已经被实用过的内存块数量, 项目定形后，可以将 DMEM_BUFFER_SIZE 的值设置为状态机准备完成后对应的 bufferUsed 的值
static uint8_t SM_MEM DMEMORY[DMEM_BUFFER_SIZE]; // 用于存放状态机使用的内存

// 管理DMEMORY资源的申请事务
static uint8_t SM_MEM* DynMemGet(size_t byteSize) {
    size_t alignedUsed;
    uint8_t SM_MEM* pMem;

    if (0 == byteSize) {
        return 0;
    }

    // 进行字节对齐
    alignedUsed = DMEM_ALIGN_UP(bufferUsed);

    // 要申请的内存块大小，不能大于剩余的buffer大小
    if (byteSize > DMEM_BUFFER_SIZE - alignedUsed) {
        return 0;
    }

    // 返回对齐后的buffer地址，并更新使用量
    pMem = &DMEMORY[alignedUsed];
    bufferUsed = alignedUsed + byteSize;

    return pMem;
}

/*
初始化状态机
*/
void fsm_init(smPtr_t pSm, uint8_t stateIDs_count, uint8_t stateID_default, void (*warningFunc)(void), smActionFunc_t actionAfterDo) {
    uint8_t i;
    uint8_t SM_MEM* dyMM;  // 用于临时存放申请到的内存块地址

    if (IS_NULL(pSm) || stateID_default >= stateIDs_count || stateIDs_count == 0) {
        if (IS_pSafe(warningFunc)) {
            warningFunc();
        }
        while (1) {
        }
    } else {
        pSm->stateID_default = stateID_default;
        pSm->stateIDs_Count = stateIDs_count;
        pSm->stateID = pSm->stateID_default;
        pSm->roundCounter = 0;
    }

    pSm->actionAfterDo = actionAfterDo;
    pSm->warningOn = warningFunc;

    dyMM = DynMemGet((sizeof(uint32_t) * pSm->stateIDs_Count));
    if (IS_NULL(dyMM)) {  // 如果内存分配不成功，则死在这里
        if (IS_pSafe(pSm->warningOn)) {
            pSm->warningOn();
        }
        while (1) {
        }
    } else {
        pSm->enterCounterOf = (uint32_t SM_MEM*)dyMM;
    }

    pSm->latched = false;
#if defined(SM_BUFFER_FULL) || defined(SM_BUFFER_PART)
    pSm->buffer.ptr = 0;     // 初始化状态机的 buffer.ptr 指针
#endif

    dyMM = DynMemGet(sizeof(smUnit_t) * pSm->stateIDs_Count);
    if (IS_NULL(dyMM)) {  // 如果内存分配不成功，则死在这里
        if (IS_pSafe(pSm->warningOn)) {
            pSm->warningOn();
        }
        while (1) {
        }
    } else {
        pSm->pSMChain = (smUnit_t SM_MEM*)dyMM;
    }

    // 遍历数组,将其每一个状态的状态ID设置为数组的序号,这与 unsigned int 的定义是一致的
    for (i = 0; i < pSm->stateIDs_Count; i++) {
        pSm->pSMChain[i].stateID = i;
        pSm->pSMChain[i].stateID_l = pSm->stateIDs_Count;  // 默认的前一状态为 stateID_end
        pSm->pSMChain[i].latched = false;
        pSm->pSMChain[i].actions.pDoAction = 0;
        pSm->pSMChain[i].actions.pEnterAction = 0;
        pSm->pSMChain[i].actions.pExitAction = 0;
        pSm->pSMChain[i].events = 0;
        pSm->pSMChain[i].pSm = pSm;  // 登记状态机的指针
#if defined(ST_BUFFER_FULL) || defined(ST_BUFFER_PART)
        pSm->pSMChain[i].buffer.ptr = 0;     // 初始化各状态的 buffer.ptr 指针
#endif

        // 初始化内部变量
        pSm->pSMChain[i].roundCounter = 0;

        // 同步设置该状态的出现次数为0
        pSm->enterCounterOf[i] = 0;
    }
}

/*
将指定的状态机，复位到默认的状态
*/
void fsm_reset(smPtr_t pSm) {
    uint8_t i;
    smUnitPtr_t st;

    if (IS_NULL(pSm) || IS_NULL(pSm->pSMChain) || IS_NULL(pSm->enterCounterOf)) {
        if (IS_pSafe(pSm) && IS_pSafe(pSm->warningOn)) {
            pSm->warningOn();
        }
        while (1) {
        }
    }

    if (pSm->stateID >= pSm->stateIDs_Count) {
        if (IS_pSafe(pSm) && IS_pSafe(pSm->warningOn)) {
            pSm->warningOn();
        }
        while (1) {
        }
    }

    st = &pSm->pSMChain[pSm->stateID];
    st->latched = false;  // 强行解除当前状态的状态锁
    if (IS_pSafe(st->actions.pExitAction)) {
        st->actions.pExitAction(st);
    }  // 执行当前状的退出事件
    // 考虑到状态机复位后，状态机未必能及时轮询运行（例如子状态的状态机，依懒于父状态机的轮询调用），所以：
    // 新状态的 enter 事件，将在状态机轮询时执行，这样可以保障状态机执行是连续的

    // 复位状态机
    pSm->roundCounter = 0;  // 复位状态机的轮询次数
    pSm->stateID = pSm->stateID_default;

// 复位buffer
#if defined(SM_BUFFER_FULL) || defined(SM_BUFFER_PART) || defined(SM_BUFFER_TINY)
    memset(&pSm->buffer, 0, sizeof(smBuffer_t));
#endif

    // 复位各状态出现的次数值
    for (i = 0; i < pSm->stateIDs_Count; i++) {
        pSm->enterCounterOf[i] = 0;
        pSm->pSMChain[i].stateID_l = pSm->stateIDs_Count;
        pSm->pSMChain[i].latched = false;
        pSm->pSMChain[i].roundCounter = 0;

// 复位各状态的buffer
#if defined(ST_BUFFER_FULL) || defined(ST_BUFFER_PART) || defined(ST_BUFFER_TINY)
        memset(&pSm->pSMChain[i].buffer, 0, sizeof(stBuffer_t));
#endif
    }
}

/*
向指定的状态机注册事件,将指定的事件注册到对应的状态下,但需要注意:
事件的执行由前向后，满足后立即跳转，不再判定后面的事件；所以注册事件时,请将高优先级的事件先行注册,低优先级的事件后注册
*/
void fsm_eventSignUp(smPtr_t pSm, uint8_t stateID, uint8_t nextState, smEventFunc_t pEventForGoing) {
    smEventPtr_t stEvent = 0;
    smEventPtr_t p = 0;
    uint8_t SM_MEM* dyMM;  // 用于临时存放申请到的内存块地址

    // 如果 __pStateMachine 没有初始化, 无法注册事件
    if (IS_NULL(pSm) || IS_NULL(pSm->pSMChain)) {
        if (IS_pSafe(pSm) && IS_pSafe(pSm->warningOn)) {
            pSm->warningOn();
        }
        while (1) {
        }
    }

    // 如果要注册的stateID不合理
    if (pSm->stateIDs_Count <= stateID) {
        if (IS_pSafe(pSm->warningOn)) {
            pSm->warningOn();
        }
        while (1) {
        }
    }

    // 如果要注册的nextState不合理
    if (pSm->stateIDs_Count <= nextState) {
        if (IS_pSafe(pSm->warningOn)) {
            pSm->warningOn();
        }
        while (1) {
        }
    }

    // 如果跳转事件为空
    if (IS_NULL(pEventForGoing)) {
        if (IS_pSafe(pSm->warningOn)) {
            pSm->warningOn();
        }
        while (1) {
        }
    }

    dyMM = DynMemGet(sizeof(struct stateMachine_event_s));
    if (IS_NULL(dyMM)) {
        if (IS_pSafe(pSm->warningOn)) {
            pSm->warningOn();
        }
        while (1) {
        }
    }

    if (IS_NULL(pSm->pSMChain[stateID].events)) {
        pSm->pSMChain[stateID].events = (smEventPtr_t)dyMM;
        pSm->pSMChain[stateID].events->pEventForGoing = pEventForGoing;
        pSm->pSMChain[stateID].events->nextState = nextState;
        pSm->pSMChain[stateID].events->nextEvent = 0;
    } else {
        p = (smEventPtr_t)dyMM;
        p->pEventForGoing = pEventForGoing;
        p->nextState = nextState;
        p->nextEvent = 0;
        for (stEvent = pSm->pSMChain[stateID].events;; stEvent = stEvent->nextEvent) {
            if (IS_NULL(stEvent->nextEvent)) {
                stEvent->nextEvent = p;
                break;
            }
        }
    }
}

/*
向指定的状态机注册动作,将指定的事件注册到对应的状态下
*/
void fsm_actionSignUp(smPtr_t pSm, uint8_t stateID, smActionFunc_t pEnter, smActionFunc_t pDo, smActionFunc_t pExit) {
    // 如果状态机或者状态链没有初始化, 无法注册动作
    if (IS_NULL(pSm) || IS_NULL(pSm->pSMChain)) {
        if (IS_pSafe(pSm) && IS_pSafe(pSm->warningOn)) {
            pSm->warningOn();
        }
        while (1) {
        }
    }

    // 如果要注册的stateID不合理
    if (pSm->stateIDs_Count <= stateID) {
        if (IS_pSafe(pSm->warningOn)) {
            pSm->warningOn();
        }
        while (1) {
        }
    }

    pSm->pSMChain[stateID].actions.pEnterAction = pEnter;
    pSm->pSMChain[stateID].actions.pDoAction = pDo;
    pSm->pSMChain[stateID].actions.pExitAction = pExit;
}

/* =====================================================================
 * 【overlay 警示】本函数通过函数指针调用 pDo / pEnter / pExit /
 * pEventForGoing，链接器看不见这些调用边，可能把这里的 p / st / stNew
 * 与回调链上任意函数的局部变量分到同一地址，运行时互相覆盖。
 * 典型症状：roundCounter 不再增长、回调返回后 st 指针变味、周期动作或
 * 周期显示失效 —— 而业务代码看起来毫无破绽。
 * 一句话判据、三步排查、两种处理方式见 stateMachine.h 顶部注释。
 * ===================================================================== */
/*
运行指定的状态机
*/
/* reentrant 是本框架的关键属性，不是优化：
 *   p / st / stNew 必须在 pEnterAction / pDoAction / pEventForGoing / actionAfterDo（全是
 *   函数指针调用）返回之后继续有效，而链接器看不见这些边。标 reentrant 让它们进模拟栈
 *   （每调用一帧），既躲开 overlay 的覆盖，又允许“回调里再跑一个状态机”的嵌套用法。
 *   三个局部变量一律不许加 static —— static 会把变量钉回固定地址，重入立刻失效。 */
void fsm_run(smPtr_t pSm) reentrant {
    smEventPtr_t p = 0;
    smUnitPtr_t st = 0;
    smUnitPtr_t stNew = 0;

    // 如果状态机或者状态链没有初始化, 无法注册动作
    if (IS_NULL(pSm) || IS_NULL(pSm->pSMChain) || IS_NULL(pSm->enterCounterOf) || pSm->stateID >= pSm->stateIDs_Count) {
        if (IS_pSafe(pSm) && IS_pSafe(pSm->warningOn)) {
            pSm->warningOn();
        }
        while (1) {
        }
    }

    if (pSm->latched) {       // 如果状态机被锁，则不运行任何实际逻辑
        pSm->roundCounter++;  // 只更新计数值
        return;
    }

    // 获取当前的状态单元
    st = &pSm->pSMChain[pSm->stateID];
    stNew = 0;

    // 如果是第一次轮询状态机，则需要先执行一次Enter动作 和Do动作
    // 注意：在 fsm_reset/fsm_init 时，会把 st->stateID_l 置成 pSm->stateIDs_Count，这是判断是否首次进入的依据
    if (pSm->stateIDs_Count == st->stateID_l) {
        pSm->roundCounter = 0;  // 复位状态机计数
        st->roundCounter = 0;   // 复位状态计数
        st->stateID_l = st->stateID;
        pSm->enterCounterOf[st->stateID]++;

        if (IS_pSafe(st->actions.pEnterAction)) {
            st->actions.pEnterAction(st);
        }  // 如果有enter事件，则执行之
        if (IS_pSafe(st->actions.pDoAction)) {
            st->actions.pDoAction(st);
        }  // 如果有do事件，则执行之
        if (IS_pSafe(pSm->actionAfterDo)) {
            pSm->actionAfterDo(st);
        }  // 如果有actionAfterDo事件，则执行之

        // 本轮完成，更新计数值
        st->roundCounter++;
    } else {
        // 如果这个状态有定义事件，并且没有被锁，则检测跳转事件是否发生
        if (IS_pSafe(st->events) && !st->latched) {
            // 轮询当前状态的的事件
            for (p = st->events; IS_pSafe(p); p = p->nextEvent) {
                // 如果这个事件存在目标状态(stateID_end 不被识为有效的目标状态)
                if (pSm->stateIDs_Count > p->nextState) {
                    if (IS_pSafe(p->pEventForGoing) && go == p->pEventForGoing(st)) {
                        // 如果跳转到了其它的状态，则将新状态赋值给 stNew
                        if (pSm->stateID != p->nextState) {
                            // 找到要跳转的目标状态
                            stNew = &pSm->pSMChain[p->nextState];
                        }

                        // 结束事件循环
                        break;
                    }
                }
            }
        }

        // 如果进入了新的状态
        if (IS_pSafe(stNew)) {
            stNew->stateID_l = st->stateID;  // 将新状态的 stateID_l 值更新为当前状态的 stateID 值

            pSm->stateID = stNew->stateID;  // 更新状态ID

            if (IS_pSafe(st->actions.pExitAction)) {  // 执行当前状态的 exit 动作
                st->actions.pExitAction(st);
            }

            pSm->enterCounterOf[stNew->stateID]++;  // 更新当前状态的进入次数

            stNew->roundCounter = 0;                         // 复位新状态计数器
            if (IS_pSafe(stNew->actions.pEnterAction)) {  // 执行新状态的 enter 动作
                stNew->actions.pEnterAction(stNew);
            }
            if (IS_pSafe(stNew->actions.pDoAction)) {  // 执行新状态的 do 动作
                stNew->actions.pDoAction(stNew);
            }
            if (IS_pSafe(pSm->actionAfterDo)) {  // 如果有actionAfterDo事件，则执行之
                pSm->actionAfterDo(stNew);
            }
            // 本轮完成，更新计数值
            stNew->roundCounter++;
        } else {                                    // 如果继续留在当前状态，则执行当前状态的逗留活动
            if (IS_pSafe(st->actions.pDoAction)) {  // 执行本状态的逗留活动
                st->actions.pDoAction(st);
            }
            if (IS_pSafe(pSm->actionAfterDo)) {  // 如果有actionAfterDo事件，则执行之
                pSm->actionAfterDo(st);
            }
            // 本轮完成，更新计数值
            st->roundCounter++;
        }
    }
    // 本轮完成，更新计数值
    pSm->roundCounter++;
}
