/* USER CODE BEGIN Header */
/**
  ******************************************************************************
  * @file           : main.c
  * @brief          : Main program body
  ******************************************************************************
  * @attention
  *
  * Copyright (c) 2026 STMicroelectronics.
  * All rights reserved.
  *
  * This software is licensed under terms that can be found in the LICENSE file
  * in the root directory of this software component.
  * If no LICENSE file comes with this software, it is provided AS-IS.
  *
  ******************************************************************************
  */
/* USER CODE END Header */
/* Includes ------------------------------------------------------------------*/
#include "main.h"

/* Private includes ----------------------------------------------------------*/
/* USER CODE BEGIN Includes */
#include "bootloader.h"
#include <stdio.h>
/* USER CODE END Includes */

/* Private typedef -----------------------------------------------------------*/
/* USER CODE BEGIN PTD */

/* USER CODE END PTD */

/* Private define ------------------------------------------------------------*/
/* USER CODE BEGIN PD */

/* USER CODE END PD */

/* Private macro -------------------------------------------------------------*/
/* USER CODE BEGIN PM */

/* USER CODE END PM */

/* Private variables ---------------------------------------------------------*/

COM_InitTypeDef BspCOMInit;

/* USER CODE BEGIN PV */
/* Set to 1 by the EXTI callback when the USER button is pressed. */
static volatile uint8_t g_button_pressed = 0U;
/* USER CODE END PV */

/* Private function prototypes -----------------------------------------------*/
void SystemClock_Config(void);
static void MPU_Config(void);
static void MX_GPIO_Init(void);
/* USER CODE BEGIN PFP */
static void BL_Run(void);
/* USER CODE END PFP */

/* Private user code ---------------------------------------------------------*/
/* USER CODE BEGIN 0 */

/**
 * @brief  Core bootloader sequence.
 *
 * Called once after all BSP peripherals are ready.
 * Flow:
 *   - Print a startup banner over UART.
 *   - Blink LED_GREEN every BL_BLINK_PERIOD_MS for BL_TIMEOUT_MS total.
 *   - If the USER button is pressed at any point → stay in bootloader.
 *   - After the countdown → validate and jump to the application.
 *   - If no valid application → blink LED_RED forever.
 */
static void BL_Run(void)
{
    printf("\r\n========================================\r\n");
    printf("  STM32H7A3 Secure Bootloader  v2.0\r\n");
    printf("  App address : 0x%08lX\r\n", (uint32_t)APP_START_ADDRESS);
    printf("  Hold USER button to stay in bootloader\r\n");
    printf("========================================\r\n");

    /* --- Countdown with LED_GREEN blink ----------------------------------- */
    uint32_t elapsed   = 0U;
    uint32_t led_timer = 0U;
    uint8_t  led_state = 0U;

    printf("  Waiting %lu ms ...\r\n", (uint32_t)BL_TIMEOUT_MS);

    while (elapsed < BL_TIMEOUT_MS)
    {
        /* Blink LED_GREEN */
        if ((HAL_GetTick() - led_timer) >= BL_BLINK_PERIOD_MS)
        {
            led_timer = HAL_GetTick();
            led_state ^= 1U;
            if (led_state) { BSP_LED_On(LED_GREEN); }
            else           { BSP_LED_Off(LED_GREEN); }
        }

        /* Check button (polled — button is in EXTI mode so the flag is set
           by BSP_PB_Callback, or we can just read the GPIO directly). */
        if (g_button_pressed || (BSP_PB_GetState(BUTTON_USER) == GPIO_PIN_SET))
        {
            g_button_pressed = 0U;
            BSP_LED_Off(LED_GREEN);
            printf("\r\n  USER button detected — entering update mode.\r\n");
            BL_UpdateMode();   /* asks for password, flashes firmware, reboots — never returns */
            while (1) {}
        }

        HAL_Delay(1U);
        elapsed++;
    }

    BSP_LED_Off(LED_GREEN);

    /* --- Validate application --------------------------------------------- */
    printf("\r\n  Validating application at 0x%08lX ...\r\n",
           (uint32_t)APP_START_ADDRESS);

    BL_StatusTypeDef status = BL_ValidateApp();
    if (status != BL_OK)
    {
        switch (status)
        {
            case BL_NO_APP:
                printf("  [FAIL] No application metadata found (erased / never flashed).\r\n");
                break;
            case BL_BAD_SP:
                printf("  [FAIL] Stack pointer outside valid RAM.\r\n");
                break;
            case BL_BAD_RESET_VEC:
                printf("  [FAIL] Reset vector outside the recorded image.\r\n");
                break;
            case BL_BAD_CRC:
                printf("  [FAIL] CRC32 mismatch — application image is corrupt.\r\n");
                break;
            case BL_BAD_SIG:
                printf("  [FAIL] Signature invalid — application is not authentic.\r\n");
                break;
            default:
                printf("  [FAIL] Unknown validation failure (%d).\r\n", (int)status);
                break;
        }
        printf("  SP  = 0x%08lX\r\n",
               *(__IO uint32_t*)APP_START_ADDRESS);
        printf("  PC  = 0x%08lX\r\n",
               *(__IO uint32_t*)(APP_START_ADDRESS + 4U));

        /* Blink LED_RED forever */
        while (1)
        {
            BSP_LED_Toggle(LED_RED);
            HAL_Delay(200U);
        }
    }

    printf("  [OK]  Application valid.\r\n");
    printf("  SP    = 0x%08lX\r\n", *(__IO uint32_t*)APP_START_ADDRESS);
    printf("  Reset = 0x%08lX\r\n", *(__IO uint32_t*)(APP_START_ADDRESS + 4U));
    printf("  Jumping in 500 ms ...\r\n\r\n");

    BSP_LED_On(LED_GREEN);
    HAL_Delay(500U);
    BSP_LED_Off(LED_GREEN);

    /* --- Jump ------------------------------------------------------------- */
    BL_JumpToApp();   /* does not return */
}

/* USER CODE END 0 */

/**
  * @brief  The application entry point.
  * @retval int
  */
int main(void)
{

  /* USER CODE BEGIN 1 */

  /* USER CODE END 1 */

  /* MPU Configuration--------------------------------------------------------*/
  MPU_Config();

  /* MCU Configuration--------------------------------------------------------*/

  /* Reset of all peripherals, Initializes the Flash interface and the Systick. */
  HAL_Init();

  /* USER CODE BEGIN Init */
  /* Route faults to their specific handlers instead of all escalating to
   * HardFault_Handler — gives a precise diagnostic label when one fires. */
  SCB->SHCSR |= SCB_SHCSR_MEMFAULTENA_Msk | SCB_SHCSR_BUSFAULTENA_Msk | SCB_SHCSR_USGFAULTENA_Msk;
  /* USER CODE END Init */

  /* Configure the system clock */
  SystemClock_Config();

  /* USER CODE BEGIN SysInit */

  /* USER CODE END SysInit */

  /* Initialize all configured peripherals */
  MX_GPIO_Init();

  /* Initialize leds */
  BSP_LED_Init(LED_GREEN);
  BSP_LED_Init(LED_YELLOW);
  BSP_LED_Init(LED_RED);

  /* Initialize USER push-button in EXTI mode — callback sets g_button_pressed */
  BSP_PB_Init(BUTTON_USER, BUTTON_MODE_EXTI);

  /* Initialize COM1 port (115200, 8 bits (7-bit data + 1 stop bit), no parity */
  BspCOMInit.BaudRate   = 115200;
  BspCOMInit.WordLength = COM_WORDLENGTH_8B;
  BspCOMInit.StopBits   = COM_STOPBITS_1;
  BspCOMInit.Parity     = COM_PARITY_NONE;
  BspCOMInit.HwFlowCtl  = COM_HWCONTROL_NONE;
  if (BSP_COM_Init(COM1, &BspCOMInit) != BSP_ERROR_NONE)
  {
    Error_Handler();
  }

  /* USER CODE BEGIN 2 */
  BL_Run();   /* validate app and jump — does not return if app is valid */
  /* USER CODE END 2 */

  /* Infinite loop — only reached if BL_Run() returns (should never happen) */
  /* USER CODE BEGIN WHILE */
  while (1)
  {
    BSP_LED_Toggle(LED_RED);
    HAL_Delay(100U);
    /* USER CODE END WHILE */

    /* USER CODE BEGIN 3 */
  }
  /* USER CODE END 3 */
}

/**
  * @brief System Clock Configuration
  * @retval None
  */
void SystemClock_Config(void)
{
  RCC_OscInitTypeDef RCC_OscInitStruct = {0};
  RCC_ClkInitTypeDef RCC_ClkInitStruct = {0};

  /*AXI clock gating */
  RCC->CKGAENR = 0xFFFFFFFF;

  /** Supply configuration update enable
  */
  HAL_PWREx_ConfigSupply(PWR_DIRECT_SMPS_SUPPLY);

  /** Configure the main internal regulator output voltage
  */
  __HAL_PWR_VOLTAGESCALING_CONFIG(PWR_REGULATOR_VOLTAGE_SCALE0);

  while(!__HAL_PWR_GET_FLAG(PWR_FLAG_VOSRDY)) {}

  /** Initializes the RCC Oscillators according to the specified parameters
  * in the RCC_OscInitTypeDef structure.
  */
  RCC_OscInitStruct.OscillatorType = RCC_OSCILLATORTYPE_HSI;
  RCC_OscInitStruct.HSIState = RCC_HSI_DIV1;
  RCC_OscInitStruct.HSICalibrationValue = 64;
  RCC_OscInitStruct.PLL.PLLState = RCC_PLL_ON;
  RCC_OscInitStruct.PLL.PLLSource = RCC_PLLSOURCE_HSI;
  RCC_OscInitStruct.PLL.PLLM = 4;
  RCC_OscInitStruct.PLL.PLLN = 8;
  RCC_OscInitStruct.PLL.PLLP = 2;
  RCC_OscInitStruct.PLL.PLLQ = 4;
  RCC_OscInitStruct.PLL.PLLR = 2;
  RCC_OscInitStruct.PLL.PLLRGE = RCC_PLL1VCIRANGE_3;
  RCC_OscInitStruct.PLL.PLLVCOSEL = RCC_PLL1VCOWIDE;
  RCC_OscInitStruct.PLL.PLLFRACN = 0;
  if (HAL_RCC_OscConfig(&RCC_OscInitStruct) != HAL_OK)
  {
    Error_Handler();
  }

  /** Initializes the CPU, AHB and APB buses clocks
  */
  RCC_ClkInitStruct.ClockType = RCC_CLOCKTYPE_HCLK|RCC_CLOCKTYPE_SYSCLK
                              |RCC_CLOCKTYPE_PCLK1|RCC_CLOCKTYPE_PCLK2
                              |RCC_CLOCKTYPE_D3PCLK1|RCC_CLOCKTYPE_D1PCLK1;
  RCC_ClkInitStruct.SYSCLKSource = RCC_SYSCLKSOURCE_PLLCLK;
  RCC_ClkInitStruct.SYSCLKDivider = RCC_SYSCLK_DIV1;
  RCC_ClkInitStruct.AHBCLKDivider = RCC_HCLK_DIV1;
  RCC_ClkInitStruct.APB3CLKDivider = RCC_APB3_DIV1;
  RCC_ClkInitStruct.APB1CLKDivider = RCC_APB1_DIV1;
  RCC_ClkInitStruct.APB2CLKDivider = RCC_APB2_DIV1;
  RCC_ClkInitStruct.APB4CLKDivider = RCC_APB4_DIV1;

  if (HAL_RCC_ClockConfig(&RCC_ClkInitStruct, FLASH_LATENCY_1) != HAL_OK)
  {
    Error_Handler();
  }
}

/**
  * @brief GPIO Initialization Function
  * @param None
  * @retval None
  */
static void MX_GPIO_Init(void)
{
  /* USER CODE BEGIN MX_GPIO_Init_1 */

  /* USER CODE END MX_GPIO_Init_1 */

  /* GPIO Ports Clock Enable */
  __HAL_RCC_GPIOC_CLK_ENABLE();
  __HAL_RCC_GPIOH_CLK_ENABLE();

  /* USER CODE BEGIN MX_GPIO_Init_2 */

  /* USER CODE END MX_GPIO_Init_2 */
}

/* USER CODE BEGIN 4 */

/**
 * @brief  BSP button callback — called from EXTI15_10_IRQHandler via BSP_PB_IRQHandler.
 *         Sets the global flag so BL_Run() can detect a button press.
 */
void BSP_PB_Callback(Button_TypeDef Button)
{
    if (Button == BUTTON_USER)
    {
        g_button_pressed = 1U;
    }
}

/* USER CODE END 4 */

 /* MPU Configuration */

void MPU_Config(void)
{
  MPU_Region_InitTypeDef MPU_InitStruct = {0};

  /* Disables the MPU */
  HAL_MPU_Disable();

  /** Initializes and configures the Region and the memory to be protected
  */
  MPU_InitStruct.Enable = MPU_REGION_ENABLE;
  MPU_InitStruct.Number = MPU_REGION_NUMBER0;
  MPU_InitStruct.BaseAddress = 0x0;
  MPU_InitStruct.Size = MPU_REGION_SIZE_4GB;
  MPU_InitStruct.SubRegionDisable = 0x87;
  MPU_InitStruct.TypeExtField = MPU_TEX_LEVEL0;
  MPU_InitStruct.AccessPermission = MPU_REGION_NO_ACCESS;
  MPU_InitStruct.DisableExec = MPU_INSTRUCTION_ACCESS_DISABLE;
  MPU_InitStruct.IsShareable = MPU_ACCESS_SHAREABLE;
  MPU_InitStruct.IsCacheable = MPU_ACCESS_NOT_CACHEABLE;
  MPU_InitStruct.IsBufferable = MPU_ACCESS_NOT_BUFFERABLE;

  HAL_MPU_ConfigRegion(&MPU_InitStruct);
  /* Enables the MPU */
  HAL_MPU_Enable(MPU_PRIVILEGED_DEFAULT);

}

/**
  * @brief  This function is executed in case of error occurrence.
  * @retval None
  */
void Error_Handler(void)
{
  /* USER CODE BEGIN Error_Handler_Debug */
  /* User can add his own implementation to report the HAL error return state */
  __disable_irq();
  while (1)
  {
  }
  /* USER CODE END Error_Handler_Debug */
}

#ifdef  USE_FULL_ASSERT
/**
  * @brief  Reports the name of the source file and the source line number
  *         where the assert_param error has occurred.
  * @param  file: pointer to the source file name
  * @param  line: assert_param error line source number
  * @retval None
  */
void assert_failed(uint8_t *file, uint32_t line)
{
  /* USER CODE BEGIN 6 */
  /* User can add his own implementation to report the file name and line number,
     ex: printf("Wrong parameters value: file %s on line %d\r\n", file, line) */
  /* USER CODE END 6 */
}
#endif /* USE_FULL_ASSERT */
